/*
 * jignle-session.cpp - Jingle Session
 * Copyright (C) 2019  Sergey Ilinykh
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library.  If not, see <https://www.gnu.org/licenses/>.
 *
 */

#include "jingle-session.h"

#include "jingle-active-group-extension_p.h"
#include "jingle-application.h"
#include "jingle-group-negotiation_p.h"
#include "jingle-update-xml_p.h"
#include "xmpp/jid/jid.h"
#include "xmpp_caps.h"
#include "xmpp_client.h"
#include "xmpp_encryption.h"
#include "xmpp_stream.h"
#include "xmpp_task.h"
#include "xmpp_xmlcommon.h"

#include <QPointer>
#include <QSet>
#include <QTimer>
#include <algorithm>
#include <memory>
#include <vector>

template <class T> constexpr std::add_const_t<T> &as_const(T &t) noexcept { return t; }

#if QT_VERSION < QT_VERSION_CHECK(5, 7, 0)
// this adds const to non-const objects (like std::as_const)
template <typename T> Q_DECL_CONSTEXPR typename std::add_const<T>::type &std::as_const(T &t) noexcept { return t; }
// prevent rvalue arguments:
template <typename T> void std::as_const(const T &&) = delete;
#endif

namespace XMPP { namespace Jingle {

    static bool isContentAddTieBreak(const Stanza::Error &error)
    {
        const auto name = error.appSpec.localName().isEmpty() ? error.appSpec.tagName() : error.appSpec.localName();
        return error.condition == Stanza::Error::ErrorCond::Conflict
            && error.appSpec.namespaceURI() == QLatin1String("urn:xmpp:jingle:errors:1")
            && name == QLatin1String("tie-break");
    }
    //----------------------------------------------------------------------------
    // JT - Jingle Task
    //----------------------------------------------------------------------------
    class JT : public Task {
        Q_OBJECT

        QDomElement iq_;
        Jid         to_;

    public:
        JT(Task *parent) : Task(parent) { }

        ~JT() { }

        void request(const Jid &to, const QDomElement &jingleEl)
        {
            to_ = to;
            iq_ = createIQ(doc(), "set", to.full(), id());
            iq_.appendChild(jingleEl);
        }

        void onGo()
        {
            // Signaling filters may rewrite the IQ (e.g. encrypt DTLS fingerprints) or refuse it.
            QPointer<JT> guard(this);
            client()->jingleManager()->sendFiltered(
                to_, iq_, [guard](const QDomElement &iq, const std::optional<XMPP::Stanza::Error> &error) {
                    if (!guard)
                        return;
                    if (error) {
                        // Fail as if the peer had answered with the error.
                        auto       reply  = createIQ(guard->doc(), "error", guard->to_.full(), guard->id());
                        const auto baseNS = guard->client()->hasStream() ? guard->client()->stream().baseNS()
                                                                         : QStringLiteral("jabber:client");
                        reply.appendChild(error->toXml(*guard->doc(), baseNS));
                        guard->setError(reply);
                        return;
                    }
                    guard->iq_ = iq;
                    guard->send(iq);
                });
        }

        bool take(const QDomElement &x)
        {
            if (!iqVerify(x, to_, id()))
                return false;

            if (x.attribute("type") == "error") {
                setError(x);
            } else {
                setSuccess();
            }
            return true;
        }
    };

    // Releases candidate transports which no application adopted. The transport pad
    // remains the owner; this only avoids keeping rejected candidates until session end.
    struct TransportReleaser {
        QList<QPointer<Transport>> transports;

        ~TransportReleaser()
        {
            for (const auto &transport : std::as_const(transports)) {
                if (transport)
                    transport->releaseIfUnused();
            }
        }
    };

    // Pads own candidates even before registration. Clean up abandoned parses
    // without retaining a second owning pointer across provider callbacks.
    struct ApplicationReleaser {
        QList<QPointer<Application>> applications;

        ~ApplicationReleaser()
        {
            for (const auto &application : std::as_const(applications)) {
                if (application)
                    delete application.data();
            }
        }
    };

    //----------------------------------------------------------------------------
    // Session
    //----------------------------------------------------------------------------
    class Session::Private {
    public:
        Session *q;
        Manager *manager;
        QTimer   stepTimer;
        QTimer   peerUnavailableTimer;
        bool     peerAvailable = true;
        State    state = State::Created; // state of session on our side. if it's incoming we start from Created anyaway
                                         // but Pending state is skipped
        Origin                             role = Origin::Initiator; // my role in the session
        std::optional<XMPP::Stanza::Error> lastError;
        Reason                             terminateReason;
        Reason                             lastContentReason;
        // Non-owning registries; pads are QObject children of the session and
        // remove themselves from these maps when destroyed.
        QMap<QString, ApplicationManagerPad *> applicationPads;
        QMap<QString, TransportManagerPad *>   transportPads;
        QMap<ContentKey, Application *>        contentList;
        // Non-owning registry also tracks removed and not-yet-added contents.
        // Their ApplicationManagerPad is the lifetime owner.
        QList<Application *>   trackedApplications;
        QSet<Application *>    signalingContent;
        QList<ContentGroup>    groups;
        QList<ContentGroup>    remoteGroups;
        QList<ContentGroup>    sentInitialGroups;
        QList<ContentGroup>    negotiatedGroups;
        QHash<QString, Origin> negotiatedCreators;

        struct PendingGroupExtension {
            ContentKey          content;
            QList<ContentGroup> before;
            QList<ContentGroup> offer;
            quint64             id = 0;
            QPointer<Transport> transport;
            bool                sent = false;
        };
        quint64                              nextGroupExtensionId = 0;
        std::optional<PendingGroupExtension> outgoingGroupExtension;
        std::optional<PendingGroupExtension> incomingGroupExtension;

        // XEP-0166 section 7.2.16: of two content-add actions crossing in a session the initiator's
        // overrules. The initiator answers the responder's with tie-break; the responder withdraws
        // its own (the peer refuses it) and processes the initiator's.
        class ContentAddTieBreak : public TieBreaker::Resolver {
        public:
            explicit ContentAddTieBreak(Private *d) : d(d) { }
            TieBreaker::Solution resolve(const QDomElement &, const QDomElement &) override
            {
                return d->role == Origin::Initiator ? TieBreaker::Solution::Break : TieBreaker::Solution::Postpone;
            }
            void retry(const TieBreaker::RetryContext &context) override
            {
                if (!isContentAddTieBreak(context.localError))
                    return;
                for (const auto &key : std::as_const(d->withdrawnContentAdds)) {
                    auto app = d->contentList.value(key);
                    if (app && app->state() == State::Unacked && app->retriesContentAdd())
                        d->retryContentAdds.insert(key);
                }
                d->planStep();
            }

        private:
            Private *d;
        };
        ContentAddTieBreak       contentAddTieBreak { this };
        TieBreaker::Registration contentAddTieBreakRegistration;
        // Our contents whose content-add lost a tie-break: outside every group, waiting for the refusal.
        QSet<ContentKey>       withdrawnContentAdds;
        QSet<ContentKey>       retryContentAdds;
        QSet<ContentKey>       contentAddsAwaitingWinner;
        QHash<ContentKey, int> contentAddRetries;
        // False: not prepared yet; true: suspended RTP offer awaiting a new transport.
        QMap<ContentKey, bool> deferredContentAdds;

        // not yet acccepted applications from initial incoming request
        QList<Application *> initialIncomingUnacceptedContent;

        // session level updates. session-info for example or some rejected apps
        QHash<Action, OutgoingUpdate> outgoingUpdates;

        QString sid;
        Jid     origFrom;   // "from" attr of IQ.
        bool    mucPeer = false;
        Jid     otherParty; // either "from" or initiator/responder. it's where to send all requests.
        Jid     localParty; // that one will be set as initiator/responder if provided
        Session::PeerAuthentication peerAuthentication;
        QString                     encryptionMethodId;
        QString                     preferredEncryptionMethod;
        QPointer<EncryptedSession>  encryptionSession;
        EncryptionPolicy            encryptionPolicy         = EncryptionPolicy::Disabled;
        bool                        waitingAck               = false;
        bool                        needNotifyGroup          = false; // whenever grouping info changes
        bool                        initiationRequested      = false;
        bool                        groupingAllowed          = false;
        bool                        automaticGroupingEnabled = true;
        bool                        localGroupingsExplicit   = false;
        bool                        automaticGroupingsActive = false;

        void setSessionFinished()
        {
            if (state == State::Finished)
                return;
            QPointer<Session> guard(q);
            state = State::Finished;
            stepTimer.stop();
            peerUnavailableTimer.stop();
            if (encryptionSession) {
                encryptionSession->close();
                encryptionSession = nullptr;
            }
            waitingAck = false;
            q->tieBreaker()->clear();
            if (!guard)
                return;
            signalingContent.clear();
            QList<QPointer<Application>> contents;
            for (auto app : std::as_const(trackedApplications))
                contents.append(app);
            for (const auto &app : std::as_const(contents)) {
                if (app && app->state() != State::Finished)
                    app->incomingRemove(terminateReason);
                if (!guard)
                    return;
                // Some applications are already stopping asynchronously.
                // Session teardown still imposes a terminal state.
                if (app && app->state() != State::Finished)
                    app->setState(State::Finished);
                if (!guard)
                    return;
            }
            emit q->terminated();
            if (!guard)
                return;
            contentList.clear();
            for (const auto &app : std::as_const(contents)) {
                if (app)
                    app->deleteLater();
            }
            q->deleteLater();
        }

        QList<QDomElement> genGroupingXML(const QList<ContentGroup> &source)
        {
            QList<QDomElement> ret;
            if (!groupingAllowed)
                return ret;

            QDomDocument &doc = *manager->client()->doc();

            for (const auto &group : source) {
                auto g = doc.createElementNS(QLatin1String("urn:xmpp:jingle:apps:grouping:0"), QLatin1String("group"));
                g.setAttribute(QLatin1String("semantics"), group.semantics);
                for (auto const &name : group.contents) {
                    auto c = doc.createElementNS(QLatin1String("urn:xmpp:jingle:apps:grouping:0"),
                                                 QLatin1String("content"));
                    c.setAttribute(QLatin1String("name"), name);
                    g.appendChild(c);
                }
                ret.append(g);
            }
            return ret;
        }

        template <void (SessionManagerPad::*func)()> void notifyPads()
        {
            // A pad callback may reenter and destroy the session together with its pads.
            QList<QPointer<SessionManagerPad>> pads;
            for (const auto &pad : std::as_const(transportPads))
                pads.append(pad);
            for (const auto &pad : std::as_const(applicationPads))
                pads.append(pad);
            for (const auto &pad : std::as_const(pads)) {
                if (pad)
                    (pad.data()->*func)();
            }
        }

        bool updateContainsContent(const QList<QDomElement> &update, const ContentKey &key) const
        {
            for (const auto &element : update) {
                if ((element.localName().isEmpty() ? element.tagName() : element.localName())
                    != QLatin1String("content"))
                    continue;
                ContentBase content(element);
                if (content.isValid() && content.name == key.first && content.creator == key.second)
                    return true;
            }
            return false;
        }

        void sendJingle(Action action, QList<QDomElement> update,
                        std::function<void(JT *)> callback = std::function<void(JT *)>())
        {
            QDomDocument &doc = *manager->client()->doc();
            Jingle        jingle(action, sid);
            // A MUC rewrites the IQ envelope, not Jingle payload attributes.
            // Let the occupant address identify us, regardless of room visibility.
            if (!mucPeer) {
                if (action == Action::SessionInitiate)
                    jingle.setInitiator(manager->client()->jid());
                else if (action == Action::SessionAccept)
                    jingle.setResponder(manager->client()->jid());
            }
            auto                xml = jingle.toXml(&doc);
            QList<ContentGroup> includedGroups;

            const int extraReasons = appendJingleActionUpdates(xml, action, update);
            if (extraReasons)
                qWarning("jingle sid=%s action=%d: discarded %d extra reason elements in batched content update",
                         qUtf8Printable(sid), int(action), extraReasons);
            QList<ContentGroup> groupUpdate;
            if (action == Action::ContentAdd && outgoingGroupExtension
                && updateContainsContent(update, outgoingGroupExtension->content)) {
                groupUpdate = outgoingGroupExtension->offer;
            } else if (action == Action::ContentAccept && incomingGroupExtension
                       && updateContainsContent(update, incomingGroupExtension->content)) {
                // RFC 9143 section 7.5.1: a newly added content cannot be
                // accepted while being moved out of the existing BUNDLE in the
                // answer. A responder that cannot accept this membership must
                // reject the content-add instead.
                groupUpdate = incomingGroupExtension->offer;
            } else if (needNotifyGroup
                       && (action == Action::SessionInitiate || action == Action::SessionAccept
                           || action == Action::ContentAdd || action == Action::ContentAccept)) {
                groupUpdate = groups;
            }

            if (!groupUpdate.isEmpty()) {
                const auto xmls = genGroupingXML(groupUpdate);
                if (!xmls.isEmpty())
                    includedGroups = groupUpdate;
                for (auto const &g : xmls)
                    xml.appendChild(g);
            }
            if (!groupUpdate.isEmpty()
                || (needNotifyGroup
                    && (action == Action::SessionInitiate || action == Action::SessionAccept
                        || action == Action::ContentAdd || action == Action::ContentAccept)))
                needNotifyGroup = false;

            if (action == Action::SessionInitiate) {
                // Snapshot what was actually serialized (including capability
                // filtering), not the mutable local proposal used by the UI.
                sentInitialGroups = includedGroups;
            }
            auto jt = new JT(manager->client()->rootTask());
            // The task is rooted at the Client, but its result is meaningful only
            // while this Jingle session exists. In particular session-terminate
            // commonly has no peer reply in teardown tests; do not retain the IQ
            // task until the generic Task timeout after the Session is gone.
            QObject::connect(q, &QObject::destroyed, jt, [jt]() { jt->safeDelete(); });
            jt->request(otherParty, xml);
            const auto  actionName = xml.attribute(QStringLiteral("action"));
            QStringList contentNames;
            for (const auto &element : update) {
                if (element.tagName() == QLatin1String("content"))
                    contentNames.append(element.attribute(QStringLiteral("name")));
                else if (element.tagName() == QLatin1String("reason")) {
                    const Reason reason(element);
                    qInfo("jingle sid=%s action=%s reason=%d text=%s", qUtf8Printable(sid), qUtf8Printable(actionName),
                          int(reason.condition()), qUtf8Printable(reason.text()));
                }
            }
            const auto names = contentNames.join(QLatin1Char(','));
            qInfo("jingle sid=%s iq=%s send action=%s contents=%s groups=%d", qUtf8Printable(sid),
                  qUtf8Printable(jt->id()), qUtf8Printable(actionName), qUtf8Printable(names),
                  int(includedGroups.size()));
            if (action == Action::ContentAdd && outgoingGroupExtension
                && updateContainsContent(update, outgoingGroupExtension->content))
                outgoingGroupExtension->sent = true;
            const auto tieBreakTransaction = q->tieBreaker()->outgoingStarted(action, xml);
            QObject::connect(jt, &JT::finished, q, [jt, callback, tieBreakTransaction, actionName, names, this]() {
                if (state == State::Finished)
                    return; // A late IQ result must not revive a locally ended session.
                if (jt->success())
                    q->noteIncomingActivity();
                qInfo("jingle sid=%s iq=%s completed action=%s contents=%s success=%d error=%s", qUtf8Printable(sid),
                      qUtf8Printable(jt->id()), qUtf8Printable(actionName), qUtf8Printable(names), int(jt->success()),
                      jt->success()
                          ? ""
                          : qUtf8Printable(jt->error().toString().replace(QLatin1Char('\n'), QLatin1Char(' '))));
                waitingAck = false;
                const auto error
                    = jt->success() ? std::optional<Stanza::Error>() : std::optional<Stanza::Error>(jt->error());
                // XEP-0166 unknown-session applies to the whole SID, even on a
                // transport-info sent before session-accept. There is no peer
                // session left to retry, replace a transport or terminate.
                if (error && ErrorUtil::jingleCondition(*error) == ErrorUtil::UnknownSession) {
                    lastError = error;
                    if (!terminateReason.isValid())
                        terminateReason = Reason(Reason::Gone, QStringLiteral("Peer reported unknown-session"));
                    setSessionFinished();
                    return;
                }
                QPointer<Session> session(q);
                q->tieBreaker()->outgoingFinished(tieBreakTransaction, error);
                if (!session)
                    return;
                if (callback)
                    callback(jt);
                if (!session)
                    return;
                if (!jt->success())
                    lastError = jt->error();
                q->tieBreaker()->outgoingCallbacksFinished(tieBreakTransaction);
                if (!session)
                    return;
                planStep();
            });
            waitingAck = true;
            jt->go(true);
        }

        void planStep()
        {
            if (waitingAck || state == State::Finished) {
                return;
            }
            lastError = {};
            if (!stepTimer.isActive()) {
                stepTimer.start();
            }
        }

        bool hasUnfinishedApplications() const
        {
            // Finished objects can remain registered for application/UI owners.
            // Pending proposals and signaling tails still count as live content.
            for (auto app : contentList)
                if (app->state() != State::Finished)
                    return true;
            return false;
        }

        void doStep()
        {
            if (waitingAck || state == State::Finished) {
                // in waitingAck we will return here later
                qDebug("jingle-doStep: skip step: %s", waitingAck ? "waitingAck" : "session already finished");
                return;
            }

            if (terminateReason.condition() && state != State::Finished) {
                if (state != State::Created || role == Origin::Responder) {
                    sendJingle(Action::SessionTerminate,
                               QList<QDomElement>() << terminateReason.toXml(manager->client()->doc()));
                }
                setSessionFinished();
                qDebug("jingle-doStep: the step finished the session due to terminationReason previously set");
                return;
            }

            if (state == State::Created && role == Origin::Responder) {
                // we could fail very early if something went wrong with transports init for example
                Reason reason;
                bool   all = true;
                for (auto const &c : std::as_const(contentList)) {
                    const auto upd      = c->evaluateOutgoingUpdate();
                    const bool rejected = upd.action == Action::ContentRemove || upd.action == Action::ContentReject;
                    if (c->state() < State::Finishing && !rejected) {
                        all = false;
                        break;
                    }
                    if (rejected && upd.reason.isValid())
                        reason = upd.reason;
                    else if (c->state() == State::Finished && c->lastReason().isValid())
                        reason = c->lastReason();
                }
                if (all) {
                    terminateReason = reason;
                    sendJingle(Action::SessionTerminate,
                               QList<QDomElement>() << terminateReason.toXml(manager->client()->doc()));
                    setSessionFinished();
                    qDebug("jingle-doStep: all apps finished -> session finished");
                    return;
                }
            }

            if (state == State::Created) {
                qDebug("jingle-doStep: still in Created state. exit");
                return; // should wait for user approval of send/accept
            }

            // The winner's BUNDLE extension must commit (or roll back) before
            // deriving another offer from the current negotiated topology.
            while (state == State::Active && !incomingGroupExtension && !outgoingGroupExtension
                   && contentAddsAwaitingWinner.isEmpty() && !retryContentAdds.isEmpty()) {
                const auto key = *retryContentAdds.cbegin();
                retryContentAdds.remove(key);
                QPointer<Application> app(contentList.value(key));
                if (app && app->state() == State::Unacked && app->retriesContentAdd()) {
                    QPointer<Session> session(q);
                    if (++contentAddRetries[key] > 3 || !app->retryContentAdd()) {
                        if (app && app->state() < State::Finishing)
                            app->incomingRemove(Reason(Reason::Cancel, QStringLiteral("Content-add recovery failed")));
                    }
                    if (!session)
                        return;
                    planStep();
                    return;
                }
            }

            if (outgoingUpdates.size()) {
                auto it       = outgoingUpdates.begin();
                auto action   = it.key();
                auto updates  = it.value();
                auto elements = std::get<0>(updates);
                auto cb       = std::get<1>(updates);
                outgoingUpdates.erase(it);
                sendJingle(action, elements, cb);
                qDebug("jingle-doStep: sent outgoingUpdates");
                return;
            }

            // Derive a local offer only after the earlier group transaction
            // has resolved. A queued update must never send an obsolete group.
            while (state == State::Active && !incomingGroupExtension && !outgoingGroupExtension
                   && contentAddsAwaitingWinner.isEmpty() && !deferredContentAdds.isEmpty()) {
                auto it = deferredContentAdds.begin();
                const auto key = it.key();
                const bool suspended = it.value();
                QPointer<Application> app(contentList.value(key));
                if (!app || app->state() >= State::Finishing) {
                    deferredContentAdds.erase(it);
                    continue;
                }
                QPointer<Session> guard(q);
                // Keep the entry until addContent starts the new attempt, so
                // synchronous transport callbacks cannot publish the old one.
                if (suspended) {
                    if (!app->resumeUnsentContentAdd() && guard) {
                        if (app && app->state() < State::Finishing)
                            app->remove(Reason::FailedTransport, QStringLiteral("Unable to resume local content-add"));
                        if (guard)
                            deferredContentAdds.remove(key);
                    }
                } else {
                    q->addContent(app);
                }
                if (guard)
                    planStep();
                return;
            }

            QList<QDomElement> updateXml;
            for (const auto &pad : std::as_const(applicationPads)) {
                QDomElement el = pad->takeOutgoingSessionInfoUpdate();
                if (!el.isNull()) {
                    updateXml.append(el);
                    // we can send session-info for just one application. so stop processing
                    sendJingle(Action::SessionInfo, updateXml, [](JT *jt) {
                        if (!jt->success())
                            qWarning("failure for session-info is ignored");
                    });
                    qDebug("jingle-doStep: sent session info");
                    return;
                }
            }

            typedef std::tuple<QPointer<Application>, OutgoingUpdateCB> AckHndl; // will be used from callback on iq ack
            if (state == State::ApprovedToSend) { // we are going to send session-initiate/accept (already accepted
                                                  // by the user but not sent yet)
                if (trySendSessionAcceptOrInitiate()) {
                    qDebug("jingle-doStep: session is not yet ready to be accepted/initiated");
                    return; // accepted / initiated or finished with a failure
                }
            }

            QMultiMap<Application::Update, Application *> updates;
            qDebug("jingle-doStep: %lld applications have updates", qsizetype(signalingContent.size()));
            for (auto app : std::as_const(signalingContent)) {
                if (deferredContentAdds.contains(ContentKey { app->contentName(), app->creator() }))
                    continue;
                auto updateType = app->evaluateOutgoingUpdate();
                if (updateType.action != Action::NoAction) {
                    if (state == State::ApprovedToSend && app->flags() & Application::InitialApplication) {
                        // We need pass here everthing not checked in trySendSessionAcceptOrInitiate
                        if ((role == Origin::Initiator && updateType.action == Action::ContentAdd)
                            || (role == Origin::Responder && updateType.action == Action::ContentAccept)) {
                            continue; // skip in favor of trySendSessionAcceptOrInitiate
                        }
                    }
                    updates.insert(updateType, app);
                }
            }

            QList<AckHndl> acceptApps;
            if (updates.size()) {
                auto              upd = updates.begin().key(); // NOTE maybe some actions have more priority than others
                const auto        apps = snapshotContents(updates.values(upd));
                QPointer<Session> sessionGuard(q);
                const auto        outgoingExtension = outgoingGroupExtension;
                const auto        incomingExtension = incomingGroupExtension;
                for (const auto &entry : apps) {
                    auto app = entry.application;
                    if (!app || contentList.value(entry.key) != app.data())
                        continue;
                    QList<QDomElement> xml;
                    OutgoingUpdateCB   callback;
                    std::tie(xml, callback) = app->takeOutgoingUpdate();
                    if (!sessionGuard)
                        return;
                    if (!app || contentList.value(entry.key) != app.data())
                        continue;
                    updateXml += xml;
                    if (callback)
                        acceptApps.append(AckHndl { app, callback });
                }
                if (updateXml.isEmpty())
                    return;
                const auto outgoingAction = upd.action;
                const bool completesIncomingExtension
                    = incomingExtension && updateContainsContent(updateXml, incomingExtension->content);

                // Rejecting/removing the proposed content is itself the local
                // decision to refuse the extension. Retire provisional network
                // ownership before sending that decision; established BUNDLE
                // members remain untouched.
                if (completesIncomingExtension
                    && (outgoingAction == Action::ContentReject || outgoingAction == Action::ContentRemove)) {
                    rollbackIncomingGroupExtension();
                }

                sendJingle(
                    upd.action, updateXml,
                    [this, acceptApps, outgoingAction, completesIncomingExtension, outgoingExtension,
                     incomingExtension](JT *jt) {
                        QPointer<Session> session(q);

                        // A content-accept commits the physical membership only after
                        // the peer has acknowledged our answer. Do this before the
                        // application completion callbacks can start the transport,
                        // because groupedConnectionAccepted() consults negotiatedGroups.
                        const bool currentIncoming = incomingExtension && incomingGroupExtension
                            && incomingExtension->id == incomingGroupExtension->id;
                        const bool currentOutgoing = outgoingExtension && outgoingGroupExtension
                            && outgoingExtension->id == outgoingGroupExtension->id;
                        if (outgoingAction == Action::ContentAccept && completesIncomingExtension && currentIncoming) {
                            if (jt->success()) {
                                if (!commitIncomingGroupExtension()) {
                                    rollbackIncomingGroupExtension();
                                    QPointer<Application> app(contentList.value(incomingExtension->content));
                                    if (app)
                                        app->remove(Reason::FailedTransport,
                                                    QStringLiteral("Failed to commit negotiated BUNDLE extension"));
                                    return;
                                }
                            } else {
                                rollbackIncomingGroupExtension();
                                // The offerer still owns an unresolved content-add.
                                // Remove the added content explicitly; after a timeout
                                // it may even have accepted our answer but lost the ACK.
                                const auto        &key = incomingExtension->content;
                                QList<QDomElement> cancellation { ContentBase(key.second, key.first)
                                                                      .toXml(manager->client()->doc(),
                                                                             QStringLiteral("content"), NS) };
                                cancellation += Reason(Reason::FailedTransport).toXml(manager->client()->doc());
                                outgoingUpdates.insert(Action::ContentRemove,
                                                       OutgoingUpdate { cancellation, OutgoingUpdateCB() });
                            }
                        }

                        if (outgoingAction == Action::ContentAdd && !jt->success() && currentOutgoing)
                            rollbackOutgoingGroupExtension();

                        for (const auto &h : acceptApps) {
                            auto app      = std::get<0>(h);
                            auto callback = std::get<1>(h);
                            if (app) {
                                const ContentKey key { app->contentName(), app->creator() };
                                if (outgoingAction == Action::ContentAdd && !jt->success()
                                    && isContentAddTieBreak(jt->error())) {
                                    // The error can arrive before the winning offer. In that
                                    // order there is no postponed resolver left to call retry.
                                    withdrawnContentAdds.insert(key);
                                    if (app->retriesContentAdd() && app->state() == State::Unacked) {
                                        if (!contentAddTieBreakRegistration.isPostponed()) {
                                            retryContentAdds.insert(key);
                                            contentAddsAwaitingWinner.insert(key);
                                            planStep();
                                        }
                                        continue;
                                    }
                                }
                                if (outgoingAction == Action::ContentAdd && withdrawnContentAdds.contains(key)) {
                                    if (!jt->success()) {
                                        app->setState(State::Finished);
                                        if (!session)
                                            return;
                                        continue; // Never remove content the peer already refused.
                                    }
                                    // Refused with tie-break as expected; a peer that accepted it anyway
                                    // gets it removed, since it is outside the negotiated groups.
                                    callback(jt);
                                    if (!session)
                                        return;
                                    if (app && app->state() < State::Finishing)
                                        app->remove(Reason::Cancel, QStringLiteral("Content-add lost a tie-break"));
                                    if (!session)
                                        return;
                                    continue;
                                }
                                if ((outgoingAction == Action::ContentAccept && incomingExtension
                                     && key == incomingExtension->content && !currentIncoming)
                                    || (outgoingAction == Action::ContentAdd && outgoingExtension
                                        && key == outgoingExtension->content && !currentOutgoing))
                                    continue;
                                callback(jt);
                                if (!session)
                                    return;
                            }
                        }
                        if (!session)
                            return;
                        planStep();
                    });
            } else if (state == State::Active && !hasUnfinishedApplications()) {
                // All application signaling (including final receipts/removals)
                // has drained. Retained terminal objects do not keep a session alive.
                q->terminate(lastContentReason.isValid() ? lastContentReason.condition() : Reason::Success,
                             lastContentReason.text());
            }
        }

        bool trySendSessionAcceptOrInitiate()
        {
            /*
             * For session-initiate everything is pretty much straightforward, just any content with
             * Action::ContentAdd update type has to be added. But with session-accept things are more complicated
             *   1. Local client could add its content. So we have to check content origin too.
             *   2. Remote client could add more content before local session-accept. Then we have two options
             *         a) send content-accept and skip this content in session-accept later
             *         b) don't send content-accept and accept everything with session-accept
             *      We prefer option (b) in our implementation.
             */
            typedef std::tuple<QPointer<Application>, OutgoingUpdateCB> AckHndl;
            QSet<Application *>                                         rejectedInitialContent;
            if (role == Origin::Responder) {
                int    acceptedInitialContent = 0;
                Reason rejectionReason;
                for (const auto &c : std::as_const(initialIncomingUnacceptedContent)) {
                    auto out = c->evaluateOutgoingUpdate();
                    if (out.action == Action::ContentAccept) {
                        ++acceptedInitialContent;
                        continue;
                    }
                    if (out.action == Action::ContentReject || out.action == Action::ContentRemove) {
                        rejectedInitialContent.insert(c);
                        if (!rejectionReason.isValid() && out.reason.isValid())
                            rejectionReason = out.reason;
                        continue;
                    }
                    return false; // keep waiting.
                }
                if (!acceptedInitialContent) {
                    q->terminate(rejectionReason.isValid() ? rejectionReason.condition() : Reason::Decline,
                                 rejectionReason.text());
                    return true;
                }
            } else {
                // A local initial content can fail before it is announced
                // (for example, mandatory encryption cannot be negotiated).
                // Finished applications have no outgoing update, so waiting
                // for ContentAdd would strand the unannounced session forever.
                for (const auto &c : std::as_const(contentList)) {
                    if (c->state() != State::Finished)
                        continue;
                    terminateReason = c->lastReason();
                    if (!terminateReason.isValid())
                        terminateReason = Reason(Reason::FailedApplication);
                    setSessionFinished();
                    return true;
                }
                for (const auto &c : std::as_const(contentList)) {
                    auto out = c->evaluateOutgoingUpdate();
                    if (out.action == Action::ContentRemove) {
                        lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                        XMPP::Stanza::Error::ErrorCond::BadRequest);
                        setSessionFinished();
                        return true;
                    }
                    if (out.action != Action::ContentAdd) {
                        return false; // keep waiting.
                    }
                }
            }
            Action actionToSend = Action::SessionAccept;
            State  finalState   = State::Active;
            // so all contents is ready for session-initiate. let's do it
            if (role == Origin::Initiator) {
                if (sid.isEmpty())
                    sid = manager->registerSession(q);
                actionToSend = Action::SessionInitiate;
                finalState   = State::Pending;
            }

            q->refreshAutomaticGroupings(rejectedInitialContent);
            notifyPads<&SessionManagerPad::onSend>();

            // Pads may change the proposal in onSend(). Validate after that,
            // but before consuming application updates or entering Unacked.
            if (groupingAllowed && needNotifyGroup && !q->validLocalGroupings()) {
                lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                q->terminate(Reason::IncompatibleParameters, QStringLiteral("Invalid local content grouping"));
                return true;
            }

            QList<QDomElement> contents;
            QList<AckHndl>     acceptApps;
            for (const auto &app : std::as_const(contentList)) {
                QList<QDomElement> xml;
                OutgoingUpdateCB   callback;
                std::tie(xml, callback)    = app->takeOutgoingUpdate();
                const bool rejectedInitial = role == Origin::Responder && rejectedInitialContent.contains(app);
                if (!rejectedInitial)
                    contents += xml;
                if (callback)
                    acceptApps.append(AckHndl { app, callback });
            }
            if (contents.isEmpty()) {
                q->terminate(Reason::Decline, QStringLiteral("No initial content was accepted"));
                return true;
            }

            state = State::Unacked;
            initialIncomingUnacceptedContent.clear();
            const auto acceptedInitialGroups
                = role == Origin::Responder && groupingAllowed ? groups : QList<ContentGroup> {};
            sendJingle(actionToSend, contents, [this, acceptApps, finalState, acceptedInitialGroups](JT *jt) {
                QPointer<Session> session(q);
                if (!jt->success()) {
                    qDebug("Session accept/initiate returned iq error");
                    // The peer refused it, or a signaling filter did: the session and its contents end.
                    if (!terminateReason.isValid())
                        terminateReason = Reason(Reason::FailedApplication, jt->statusString());
                    setSessionFinished();
                    return;
                }
                state = finalState;
                if (finalState == State::Active && role == Origin::Responder)
                    publishNegotiatedGroups(acceptedInitialGroups);
                for (const auto &h : acceptApps) {
                    auto app      = std::get<0>(h);
                    auto callback = std::get<1>(h);
                    if (app) {
                        callback(jt);
                        if (!session)
                            return;
                    }
                }
                if (finalState == State::Active) {
                    emit q->activated();
                }
                planStep();
            });

            return true;
        }

        Reason reason(const QDomElement &jingleEl)
        {
            QDomElement re = jingleEl.firstChildElement(QLatin1String("reason"));
            Reason      reason;
            if (!re.isNull()) {
                reason = Reason(re);
                if (!reason.isValid()) {
                    qDebug("invalid reason");
                }
            }
            return reason;
        }

        using TransportResult = std::tuple<bool, Reason::Condition, QPointer<Transport>>;
        TransportResult parseIncomingTransport(const QDomElement &contentEl)
        {
            QPointer<Session> session(q);
            auto              tel = contentEl.firstChildElement(QLatin1String("transport"));
            QString           transportNS;
            if (tel.isNull() || (transportNS = tel.namespaceURI()).isEmpty()) {
                return TransportResult { false, Reason::NoReason, QPointer<Transport>() };
            }
            auto trPad = q->transportPadFactory(transportNS);
            if (!session)
                return { false, Reason::NoReason, {} };
            if (!trPad) {
                return TransportResult { true, Reason::UnsupportedTransports, QPointer<Transport>() };
            }
            auto transport = trPad->manager()->newTransport(trPad, negateOrigin(role));
            if (!session)
                return { false, Reason::NoReason, {} };
            const bool parsed = transport && transport->update(tel);
            if (!session)
                return { false, Reason::NoReason, {} };
            if (parsed && transport) {
                return TransportResult { true, Reason::NoReason, transport };
            }
            if (transport)
                transport->releaseIfUnused();
            return TransportResult { false, Reason::NoReason, QPointer<Transport>() };
        }

        static bool sameGroupings(const QList<ContentGroup> &left, const QList<ContentGroup> &right)
        {
            return ActiveGroupExtension::same(left, right);
        }

        std::optional<QList<ContentGroup>> parseCurrentGroupings(const QDomElement &jingleEl) const
        {
            const auto       groupingNs = QStringLiteral("urn:xmpp:jingle:apps:grouping:0");
            QSet<ContentKey> available;
            for (auto it = contentList.cbegin(); it != contentList.cend(); ++it) {
                if (it.value() && it.value()->state() < State::Finishing && !withdrawnContentAdds.contains(it.key())
                    && !deferredContentAdds.contains(it.key())
                    && !(it.key().second == role && it.value()->state() < State::Unacked))
                    available.insert(it.key());
            }
            for (auto el = jingleEl.firstChildElement(); !el.isNull(); el = el.nextSiblingElement()) {
                if (el.namespaceURI() != QLatin1String("urn:xmpp:jingle:1")
                    || el.localName() != QLatin1String("content"))
                    continue;
                const ContentBase content(el);
                if (!content.isValid())
                    return std::nullopt;
                available.insert(ContentKey { content.name, content.creator });
            }

            QHash<QString, int> contentNames;
            for (const auto &key : available)
                ++contentNames[key.first];

            QList<ContentGroup> result;
            for (auto el = jingleEl.firstChildElement(); !el.isNull(); el = el.nextSiblingElement()) {
                if (el.namespaceURI() != groupingNs || el.localName() != QLatin1String("group"))
                    continue;
                ContentGroup  group { el.attribute(QStringLiteral("semantics")), {} };
                QSet<QString> seen;
                if (group.semantics.trimmed().isEmpty())
                    return std::nullopt;
                for (auto child = el.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
                    if (child.namespaceURI() != groupingNs || child.localName() != QLatin1String("content"))
                        continue;
                    const auto name = child.attribute(QStringLiteral("name"));
                    if (name.isEmpty() || seen.contains(name))
                        return std::nullopt;
                    seen.insert(name);
                    group.contents.append(name);
                }
                for (const auto &name : group.contents) {
                    if (contentNames.value(name) != 1)
                        return std::nullopt;
                }
                result.append(std::move(group));
            }
            return result;
        }

        void publishNegotiatedGroups(const QList<ContentGroup> &topology)
        {
            negotiatedGroups = topology;
            // Group references omit creator on the wire. Keep the creator
            // resolved during negotiation so retiring a later ungrouped content
            // with the same name cannot remove the established membership.
            QHash<QString, Origin> resolved;
            for (const auto &group : topology) {
                for (const auto &name : group.contents) {
                    if (negotiatedCreators.contains(name)) {
                        resolved.insert(name, negotiatedCreators.value(name));
                        continue;
                    }
                    for (auto it = contentList.cbegin(); it != contentList.cend(); ++it) {
                        if (it.key().first == name && it.value()->state() < State::Finishing
                            && !withdrawnContentAdds.contains(it.key()) && !deferredContentAdds.contains(it.key())) {
                            resolved.insert(name, it.key().second);
                            break;
                        }
                    }
                }
            }
            negotiatedCreators = std::move(resolved);
        }

        void rollbackOutgoingGroupExtension()
        {
            if (!outgoingGroupExtension)
                return;
            const auto key = outgoingGroupExtension->content;
            qInfo("jingle sid=%s content=%s BUNDLE outgoing extension rollback", qUtf8Printable(sid),
                  qUtf8Printable(key.first));
            auto transport = outgoingGroupExtension->transport;
            outgoingGroupExtension.reset();
            auto pad = transport ? transport->pad() : nullptr;
            if (pad)
                pad->rollbackGroupExtension(key);
        }

        // The responder's side of a lost content-add tie-break, before the initiator's is processed: our
        // contents end locally, as the peer refuses them. Returns false if the session was destroyed.
        bool withdrawOutgoingContentAdds()
        {
            rollbackOutgoingGroupExtension();
            QList<QPointer<Application>> withdrawn;
            for (auto it = contentList.cbegin(); it != contentList.cend(); ++it) {
                if (it.key().second == role && it.value() && it.value()->state() == State::Unacked
                    && !it.value()->flags().testFlag(Application::InitialApplication)) {
                    qInfo("jingle sid=%s content=%s content-add withdrawn after tie-break", qUtf8Printable(sid),
                          qUtf8Printable(it.key().first));
                    withdrawnContentAdds.insert(it.key());
                    withdrawn.append(it.value());
                }
            }
            QPointer<Session> session(q);
            for (const auto &app : std::as_const(withdrawn)) {
                if (app && !app->retriesContentAdd())
                    app->setState(State::Finished);
                if (!session)
                    return false;
            }
            return true;
        }

        bool commitOutgoingGroupExtension(const QList<ContentGroup> &answer)
        {
            if (!outgoingGroupExtension)
                return true;
            const auto key = outgoingGroupExtension->content;
            auto       app = contentList.value(key);
            qInfo("jingle sid=%s content=%s BUNDLE outgoing extension commit state=%d topology-current=%d",
                  qUtf8Printable(sid), qUtf8Printable(key.first), app ? int(app->state()) : -1,
                  int(sameGroupings(negotiatedGroups, outgoingGroupExtension->before)));
            if (!sameGroupings(negotiatedGroups, outgoingGroupExtension->before) || !app
                || app->state() != State::Accepted)
                return false;
            auto transport = outgoingGroupExtension->transport;
            if (!transport || app->transport() != transport)
                return false;
            auto pad = transport->pad();
            if (!pad || !pad->commitGroupExtension(key))
                return false;
            groups       = answer;
            remoteGroups = answer;
            publishNegotiatedGroups(answer);
            outgoingGroupExtension.reset();
            qInfo("jingle sid=%s content=%s BUNDLE outgoing extension committed", qUtf8Printable(sid),
                  qUtf8Printable(key.first));
            return true;
        }

        void rollbackIncomingGroupExtension()
        {
            if (!incomingGroupExtension)
                return;
            const auto key = incomingGroupExtension->content;
            qInfo("jingle sid=%s content=%s BUNDLE incoming extension rollback", qUtf8Printable(sid),
                  qUtf8Printable(key.first));
            auto transport = incomingGroupExtension->transport;
            incomingGroupExtension.reset();
            auto pad = transport ? transport->pad() : nullptr;
            if (pad)
                pad->rollbackGroupExtension(key);
        }

        bool commitIncomingGroupExtension()
        {
            if (!incomingGroupExtension)
                return true;
            const auto pending = *incomingGroupExtension;
            auto       app     = contentList.value(pending.content);
            qInfo("jingle sid=%s content=%s BUNDLE incoming extension commit state=%d topology-current=%d",
                  qUtf8Printable(sid), qUtf8Printable(pending.content.first), app ? int(app->state()) : -1,
                  int(sameGroupings(negotiatedGroups, pending.before)));
            if (!sameGroupings(negotiatedGroups, pending.before) || !app || app->state() != State::Unacked)
                return false;
            auto transport = pending.transport;
            if (!transport || app->transport() != transport)
                return false;
            auto pad = transport->pad();
            if (!pad || !pad->commitGroupExtension(pending.content))
                return false;
            groups       = pending.offer;
            remoteGroups = pending.offer;
            publishNegotiatedGroups(pending.offer);
            incomingGroupExtension.reset();
            qInfo("jingle sid=%s content=%s BUNDLE incoming extension committed", qUtf8Printable(sid),
                  qUtf8Printable(pending.content.first));
            return true;
        }

        void retireContentGrouping(const ContentKey &key)
        {
            if (withdrawnContentAdds.contains(key) || deferredContentAdds.contains(key))
                return; // never grouped; its name may belong to the initiator's content now
            if (negotiatedCreators.contains(key.first) && negotiatedCreators.value(key.first) != key.second)
                return;
            auto affects = [&key](const PendingGroupExtension &pending) {
                if (pending.content == key)
                    return true;
                for (const auto &group : pending.offer) {
                    if (group.semantics == QLatin1String("BUNDLE") && group.contents.contains(pending.content.first)
                        && group.contents.contains(key.first))
                        return true;
                }
                return false;
            };
            auto cancel = [this, &key](const std::optional<PendingGroupExtension> &pending, bool outgoing) {
                if (!pending)
                    return;
                const auto added = pending->content;
                if (outgoing)
                    rollbackOutgoingGroupExtension();
                else
                    rollbackIncomingGroupExtension();
                if (added == key)
                    return;
                // A removed established member invalidates the outstanding offer.
                // Cancel only the added content, after the current teardown boundary.
                QPointer<Application> app(contentList.value(added));
                QTimer::singleShot(0, q, [app]() {
                    if (app && app->state() < State::Finishing)
                        app->remove(Reason::Cancel, QStringLiteral("BUNDLE changed during content negotiation"));
                });
            };
            if (outgoingGroupExtension && affects(*outgoingGroupExtension))
                cancel(outgoingGroupExtension, true);
            if (incomingGroupExtension && affects(*incomingGroupExtension))
                cancel(incomingGroupExtension, false);

            auto prune = [&key](QList<ContentGroup> &topology) {
                for (auto it = topology.begin(); it != topology.end();) {
                    it->contents.removeAll(key.first);
                    if (it->contents.isEmpty())
                        it = topology.erase(it);
                    else
                        ++it;
                }
            };
            prune(groups);
            prune(remoteGroups);
            prune(negotiatedGroups);
            negotiatedCreators.remove(key.first);
            if (outgoingGroupExtension) {
                prune(outgoingGroupExtension->before);
                prune(outgoingGroupExtension->offer);
            }
            if (incomingGroupExtension) {
                prune(incomingGroupExtension->before);
                prune(incomingGroupExtension->offer);
            }
        }

        void ownApplication(Application *content)
        {
            if (!content || trackedApplications.contains(content))
                return;
            if (auto pad = content->pad()) {
                if (!pad->parent())
                    pad->setParent(q);
                content->setParent(pad);
            }
            trackedApplications.append(content);
            QObject::connect(content, &Application::destroying, q,
                             [this, content] { trackedApplications.removeAll(content); });
        }

        void addAndInitContent(Origin creator, Application *content)
        {
            ownApplication(content);
            const ContentKey key { content->contentName(), creator };
            if (contentList.value(key) == content)
                return;
            contentList.insert(key, content);
            if (state != State::Created && content->evaluateOutgoingUpdate().action != Action::NoAction) {
                signalingContent.insert(content);
            }
            QObject::connect(content, &Application::stateChanged, q, [this, key, content](State newState) {
                QPointer<Session> guard(q);
                if (newState == State::Finished)
                    lastContentReason = content->lastReason();
                if (newState >= State::Finishing)
                    retireContentGrouping(key);
                if (guard && newState == State::Finished)
                    planStep();
            });
            QObject::connect(content, &Application::updated, q, [this, content]() {
                signalingContent.insert(content);
                planStep();
            });
            QObject::connect(content, &Application::destroying, q, [this, content, key]() {
                // contentList is a live-object registry. Drop the raw pointer as
                // soon as Application teardown begins, before any QObject-level
                // destruction notification can expose a stale entry. Roll back a
                // still-provisional extension while the transport is still reachable.
                retireContentGrouping(key);
                withdrawnContentAdds.remove(key);
                deferredContentAdds.remove(key);
                retryContentAdds.remove(key);
                contentAddsAwaitingWinner.remove(key);
                contentAddRetries.remove(key);
                signalingContent.remove(content);
                initialIncomingUnacceptedContent.removeOne(content);
                if (contentList.value(key) == content)
                    contentList.remove(key);
            });
            QObject::connect(content, &Application::destroyed, q, [this, content]() {
                // Idempotent cleanup for auxiliary registries. contentList was
                // already pruned by Application::destroying.
                signalingContent.remove(content);
                initialIncomingUnacceptedContent.removeOne(content);
                planStep();
            });
        }

        enum AddContentError { Ok, Unparsed, Unexpected, Unsupported };

        std::tuple<AddContentError, Reason::Condition, QPointer<Application>> parseContentAdd(const QDomElement &ce)
        {
            QPointer<Session> session(q);
            QDomElement       descriptionEl = ce.firstChildElement(QLatin1String("description"));
            QString           descriptionNS = descriptionEl.namespaceURI();
            typedef std::tuple<AddContentError, Reason::Condition, QPointer<Application>> result;

            ContentBase       c(ce);
            auto              trpr = parseIncomingTransport(ce);
            TransportReleaser releaser { { std::get<2>(trpr) } };
            if (!session)
                return result { Unparsed, Reason::Success, nullptr };
            if (!c.isValid() || descriptionEl.isNull() || descriptionNS.isEmpty() || !std::get<0>(trpr)) {
                return result { Unparsed, Reason::Success, nullptr };
            }

            auto appPad = q->applicationPadFactory(descriptionNS);
            if (!session)
                return result { Unparsed, Reason::Success, nullptr };
            auto trReason = std::get<1>(trpr);
            if (!appPad || trReason != Reason::NoReason) {
                return result { Unsupported, trReason == Reason::NoReason ? Reason::UnsupportedApplications : trReason,
                                nullptr };
            }
            QPointer<Application> app(appPad->manager()->startApplication(appPad, c.name, c.creator, c.senders));
            ApplicationReleaser   appReleaser { { app } };
            if (!session || !app)
                return result { Unparsed, Reason::Success, nullptr };

            auto descErr = app->setRemoteOffer(descriptionEl);
            if (!session || !app)
                return result { Unparsed, Reason::Success, nullptr };
            if (descErr == Application::IncompatibleParameters) {
                return result { Unsupported, Reason::IncompatibleParameters, nullptr };
            } else if (descErr == Application::Unparsed) {
                return result { Unparsed, Reason::Success, nullptr };
            }

            const bool installed = app->setTransport(std::get<2>(trpr));
            if (!session || !app)
                return result { Unparsed, Reason::Success, nullptr };
            if (installed && !app->setRemoteContentExtensions(ce))
                return result { Unparsed, Reason::Success, nullptr };
            if (!session || !app)
                return result { Unparsed, Reason::Success, nullptr };
            appReleaser.applications.clear(); // The pad remains the sole lifetime owner.
            if (installed)
                return result { Ok, Reason::Success, app };
            // TODO We can do transport-replace in all cases where std::get<1>(trpr) != NoReason
            return result { Unsupported, Reason::IncompatibleParameters, app };
        }

        typedef std::tuple<AddContentError, Reason::Condition, QList<Application *>, QList<QDomElement>>
            ParseContentListResult;

        ParseContentListResult parseContentAddList(const QDomElement &jingleEl)
        {
            QPointer<Session>                                        session(q);
            ApplicationReleaser                                      releaser;
            QMap<QString, QPointer<Application>>                     addSet;
            QMap<QString, std::pair<QDomElement, Reason::Condition>> rejectSet;

            QString contentTag(QStringLiteral("content"));
            for (QDomElement ce = jingleEl.firstChildElement(contentTag); !ce.isNull();
                 ce             = ce.nextSiblingElement(contentTag)) {

                Private::AddContentError err;
                Reason::Condition        cond;
                QPointer<Application>    application;

                std::tie(err, cond, application) = parseContentAdd(ce);
                releaser.applications.append(application);
                if (!session)
                    return { Unparsed, cond, {}, {} };
                if (err == Private::AddContentError::Unparsed) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return ParseContentListResult(Unparsed, cond, QList<Application *>(), QList<QDomElement>());
                }

                auto contentName = ce.attribute(QLatin1String("name"));
                auto it          = addSet.find(contentName);
                if (err != Private::AddContentError::Ok) {
                    // can't continue as well
                    if (application) { // we are going to reject it completely so delete
                        delete application.data();
                        if (!session)
                            return { Unparsed, cond, {}, {} };
                    }

                    if (it == addSet.end()) {
                        // OutgoingUpdate outlives this incoming stanza. Import the
                        // rejected content into the client-owned document instead
                        // of retaining a handle into the parser-owned document.
                        auto owned = manager->client()->doc()->importNode(ce, true).toElement();
                        rejectSet.insert(contentName, std::make_pair(owned, cond));
                    } // else it was invalid alternative
                    continue;
                }

                rejectSet.remove(contentName);
                // REVIEW probably not wantBetterTransport but wantBetterApplication
                if (!application || (it != addSet.end() && !*it))
                    return { Unparsed, Reason::Success, {}, {} };
                const bool preferred = it == addSet.end() || (*it)->wantBetterTransport(application->transport());
                if (!session || !application || (it != addSet.end() && !*it))
                    return { Unparsed, Reason::Success, {}, {} };
                if (preferred) {
                    if (it == addSet.end()) {
                        addSet.insert(contentName, application);
                    } else {
                        delete it->data(); // unpreferred application
                        if (!session || !application)
                            return { Unparsed, Reason::Success, {}, {} };
                        *it = application;
                    }
                } else {
                    delete application.data();
                    if (!session)
                        return { Unparsed, Reason::Success, {}, {} };
                }
            }

            QList<Application *> applications;
            for (const auto &application : std::as_const(addSet)) {
                if (!application)
                    return { Unparsed, Reason::Success, {}, {} };
                applications.append(application.data());
            }
            releaser.applications.clear();
            if (rejectSet.size()) {
                QList<QDomElement> rejectList;
                for (auto const &i : rejectSet) {
                    rejectList.append(i.first);
                }
                return ParseContentListResult(Unsupported, rejectSet.first().second, applications, rejectList);
            }

            return ParseContentListResult(Ok, Reason::Success, applications, QList<QDomElement>());
        }

        std::tuple<AddContentError, Reason::Condition, Application *> parseContentAccept(const QDomElement &ce)
        {
            QDomElement descriptionEl = ce.firstChildElement(QLatin1String("description"));
            QDomElement transportEl   = ce.firstChildElement(QLatin1String("transport"));
            QString     descriptionNS = descriptionEl.namespaceURI();
            QString     transportNS   = transportEl.namespaceURI();
            typedef std::tuple<AddContentError, Reason::Condition, Application *> result;

            ContentBase c(ce);
            if (!c.isValid() || role != c.creator || descriptionEl.isNull() || transportEl.isNull()
                || descriptionNS.isEmpty() || transportNS.isEmpty()) {
                return result { Unparsed, Reason::NoReason, nullptr };
            }

            auto app = q->content(c.name, role);
            if (!(app && app->state() == State::Pending)) { // reaccept is possible
                return result { AddContentError::Unexpected, Reason::NoReason, app };
            }

            if (app->pad()->ns() != descriptionNS || app->transport()->pad()->ns() != transportNS) {
                // well it's more than unexpected. let's send unparsed
                return result { AddContentError::Unparsed, Reason::NoReason, app };
            }

            QPointer<Application> application(app);
            QPointer<Session>     session(q);
            auto                  ansret = app->setRemoteAnswer(descriptionEl);
            if (!session || !application)
                return result { AddContentError::Unexpected, Reason::NoReason, nullptr };
            if (contentList.value(ContentKey { c.name, c.creator }) != app)
                return result { AddContentError::Unexpected, Reason::NoReason, nullptr };
            if (ansret == Application::Unparsed)
                return result { AddContentError::Unparsed, Reason::NoReason, app };

            if (ansret == Application::IncompatibleParameters || app->state() != State::Accepted) {
                // parsed but was not accepted. so it's somehow incompatible
                return result { AddContentError::Unsupported, Reason::IncompatibleParameters, app };
            }

            return result { AddContentError::Ok, Reason::Success, app };
        }

        std::tuple<bool, QList<Application *>> parseContentAcceptList(const QDomElement &jingleEl)
        {
            QPointer<Session> session(q);
            struct AnswerTransport {
                QPointer<Application>        application;
                QPointer<Transport>          transport;
                QDomElement                  xml;
                Transport::PreparedUpdatePtr prepared;
            };
            std::vector<AnswerTransport> transports;
            QSet<ContentKey>             seen;
            // Validate the entire envelope and prepare transport payloads before
            // setRemoteAnswer() can advance any application or queue network work.
            for (auto ce = jingleEl.firstChildElement(QStringLiteral("content")); !ce.isNull();
                 ce      = ce.nextSiblingElement(QStringLiteral("content"))) {
                const ContentBase cb(ce);
                const ContentKey  key { cb.name, cb.creator };
                const auto        app         = contentList.value(key);
                const auto        description = ce.firstChildElement(QStringLiteral("description"));
                const auto        transport   = ce.firstChildElement(QStringLiteral("transport"));
                if ((!ce.namespaceURI().isEmpty() && ce.namespaceURI() != NS) || !cb.isValid() || cb.creator != role
                    || seen.contains(key) || !app || app->state() != State::Pending || !app->transport()
                    || description.isNull() || transport.isNull() || description.namespaceURI() != app->pad()->ns()
                    || transport.namespaceURI() != app->transport()->pad()->ns()
                    || !description.nextSiblingElement(QStringLiteral("description")).isNull()
                    || !transport.nextSiblingElement(QStringLiteral("transport")).isNull()) {
                    if (!session)
                        return { true, {} };
                    lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                    return { false, {} };
                }
                seen.insert(key);
                auto prepared = app->transport()->prepareUpdate(transport);
                if (!prepared && prepared.status != Transport::PrepareUpdateStatus::Unsupported) {
                    if (!session)
                        return { true, {} };
                    lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                    return { false, {} };
                }
                // Older external transport providers keep their update() entry
                // point, but it is invoked only after the whole answer validates.
                transports.push_back({ app, app->transport(), transport, std::move(prepared.update) });
            }
            if (seen.isEmpty()) {
                lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                return { false, {} };
            }

            QMap<QString, QPointer<Application>>                     acceptSet;
            QMap<QString, std::pair<QDomElement, Reason::Condition>> rejectSet;

            QString contentTag(QStringLiteral("content"));
            for (QDomElement ce = jingleEl.firstChildElement(contentTag); !ce.isNull();
                 ce             = ce.nextSiblingElement(contentTag)) {

                Private::AddContentError err;
                Reason::Condition        cond;
                Application             *app;

                std::tie(err, cond, app) = parseContentAccept(ce);
                if (!session)
                    return { true, {} };
                if (err == Private::AddContentError::Unparsed || err == Private::AddContentError::Unexpected) {
                    for (auto &a : acceptSet) {
                        if (a)
                            a->setState(State::Pending); // reset state to pending for already passed validation before
                                                         // passing error back
                    }
                    if (!session)
                        return { true, {} };
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    err == Private::AddContentError::Unexpected
                                                        ? XMPP::Stanza::Error::ErrorCond::UnexpectedRequest
                                                        : XMPP::Stanza::Error::ErrorCond::BadRequest);
                    if (err == Private::AddContentError::Unexpected) {
                        ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                    }
                    return std::tuple<bool, QList<Application *>>(false, QList<Application *>());
                }

                auto contentName = app->contentName();
                auto it          = acceptSet.find(contentName);
                auto rit         = rejectSet.find(contentName);
                if (it != acceptSet.end() || rit != rejectSet.end()) {
                    // duplicates are not allowed in accept request
                    for (auto &a : acceptSet) {
                        if (a)
                            a->setState(State::Pending); // reset state to pending for already passed validation before
                                                         // passing error back
                    }
                    if (!session)
                        return { true, {} };
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return std::tuple<bool, QList<Application *>>(false, QList<Application *>());
                }

                if (err != Private::AddContentError::Ok) {
                    app->setState(State::Finished); // we can't keep working with this content for whatever reason. if
                                                    // "accept" failed there is no fallback
                    if (!session)
                        return { true, {} };
                    // This set is captured by a queued callback. Keep the XML
                    // in the client-owned document so the incoming stanza may die
                    // immediately after this handler returns.
                    auto owned = manager->client()->doc()->importNode(ce, true).toElement();
                    rejectSet.insert(
                        contentName,
                        std::make_pair(owned,
                                       cond)); // NOTE, probably instead of ce we have to generate original description
                    continue;
                }
                acceptSet.insert(contentName, app);
            }

            for (auto &entry : transports) {
                auto app = entry.application;
                if (!app || app->state() != State::Accepted || app->transport() != entry.transport)
                    continue;
                const bool applied = entry.prepared ? entry.transport->commitPreparedUpdate(std::move(entry.prepared))
                                                    : entry.transport->update(entry.xml);
                if (!session)
                    return { true, {} };
                if (!applied) {
                    for (auto accepted : acceptSet)
                        if (accepted)
                            accepted->setState(State::Pending);
                    if (!session)
                        return { true, {} };
                    return { false, {} };
                }
            }

            if (rejectSet.size()) {
                QTimer::singleShot(0, q, [this, rejectSet]() mutable {
                    auto               cond = rejectSet.first().second;
                    QList<QDomElement> rejects;
                    for (auto const &i : std::as_const(rejectSet)) {
                        rejects.append(i.first);
                    }
                    rejects += Reason(cond).toXml(manager->client()->doc());
                    outgoingUpdates.insert(Action::ContentRemove,
                                           OutgoingUpdate { rejects, [this, rejects](bool) {
                                                               for (auto &r : rejects) {
                                                                   ContentBase c(r);
                                                                   delete contentList.take(ContentKey { c.name, role });
                                                               }
                                                               if (contentList.isEmpty()) {
                                                                   // the other party has to generate session-terminate
                                                                   // but we do not care already
                                                                   setSessionFinished();
                                                               }
                                                           } });
                });
            }
            QList<Application *> accepted;
            for (const auto &application : std::as_const(acceptSet)) {
                if (application)
                    accepted.append(application.data());
            }
            return { true, accepted };
        }

        bool handleIncomingContentAdd(const QDomElement &jingleEl)
        {
            if (role == Origin::Responder && contentAddTieBreakRegistration.isPostponed()
                && !withdrawOutgoingContentAdds())
                return true;
            std::optional<QList<ContentGroup>>          peerGroups;
            std::optional<ActiveGroupExtension::Result> groupChange;
            QSet<QString>                               stanzaContentNames;

            if (state == State::Active) {
                bool hasGroupUpdate = false;
                for (auto el = jingleEl.firstChildElement(); !el.isNull(); el = el.nextSiblingElement()) {
                    if (el.namespaceURI() == QLatin1String("urn:xmpp:jingle:apps:grouping:0")
                        && el.localName() == QLatin1String("group")) {
                        hasGroupUpdate = true;
                    }
                    if (el.namespaceURI() == QLatin1String("urn:xmpp:jingle:1")
                        && el.localName() == QLatin1String("content")) {
                        const auto name = el.attribute(QStringLiteral("name"));
                        if (!name.isEmpty())
                            stanzaContentNames.insert(name);
                    }
                }

                if (hasGroupUpdate) {
                    peerGroups = parseCurrentGroupings(jingleEl);
                    if (!peerGroups) {
                        lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                        XMPP::Stanza::Error::ErrorCond::BadRequest);
                        return false;
                    }
                    groupChange = ActiveGroupExtension::classify(negotiatedGroups, *peerGroups, stanzaContentNames);
                    if (groupChange->kind == ActiveGroupExtension::Kind::Invalid
                        || (groupChange->kind == ActiveGroupExtension::Kind::Extension
                            && (incomingGroupExtension || (outgoingGroupExtension && outgoingGroupExtension->sent)))) {
                        lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                        XMPP::Stanza::Error::ErrorCond::UnexpectedRequest);
                        ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                        return false;
                    }
                }
            }

            QSet<ContentKey> additions;
            for (auto ce = jingleEl.firstChildElement(QStringLiteral("content")); !ce.isNull();
                 ce      = ce.nextSiblingElement(QStringLiteral("content"))) {
                const ContentBase cb(ce);
                const ContentKey  key { cb.name, cb.creator };
                if ((!ce.namespaceURI().isEmpty() && ce.namespaceURI() != NS) || !cb.isValid()
                    || cb.creator != negateOrigin(role) || contentList.contains(key)) {
                    lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                additions.insert(key);
            }
            if (additions.isEmpty()) {
                lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                return false;
            }

            Private::AddContentError err;
            Reason::Condition        cond;
            QList<Application *>     apps;
            QList<QDomElement>       rejects;

            QPointer<Session> session(q);
            std::tie(err, cond, apps, rejects) = parseContentAddList(jingleEl);
            if (!session)
                return true;
            switch (err) {
            case Private::AddContentError::Unparsed:
            case Private::AddContentError::Unexpected:
                lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                XMPP::Stanza::Error::ErrorCond::BadRequest);
                if (err == Private::AddContentError::Unexpected) {
                    ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                }
                return false;
            case Private::AddContentError::Unsupported:
                rejects += Reason(cond).toXml(manager->client()->doc());
                outgoingUpdates.insert(Action::ContentReject, OutgoingUpdate { rejects, OutgoingUpdateCB() });
                break;
            case Private::AddContentError::Ok:
                break;
            }

            const Origin remoteRole = negateOrigin(role);
            if (groupChange && groupChange->kind == ActiveGroupExtension::Kind::Extension && peerGroups) {
                Application *extensionApp = nullptr;
                for (auto app : std::as_const(apps)) {
                    if (!app || app->contentName() != groupChange->addedName)
                        continue;
                    if (extensionApp || app->creator() != remoteRole) {
                        qDeleteAll(apps);
                        lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                        XMPP::Stanza::Error::ErrorCond::BadRequest);
                        return false;
                    }
                    extensionApp = app;
                }

                // If this specific content was unsupported, ContentReject is
                // already queued and there is no group answer to commit. For a
                // supported content, RFC 9143 section 7.5.1 does not permit an
                // answer that accepts the new content while moving it out of the
                // proposed BUNDLE. If we cannot share the established transport,
                // reject the content-add rather than inventing an independent
                // content-accept fallback.
                if (extensionApp) {
                    bool share = groupingAllowed && automaticGroupingEnabled && !localGroupingsExplicit
                        && extensionApp->allowsSharedTransport();
                    const auto newTransport = extensionApp->transport();
                    share = share && newTransport && newTransport->pad() && newTransport->supportsSharedTransport();
                    if (share) {
                        const auto &beforeGroup = negotiatedGroups.at(groupChange->groupIndex);
                        const auto  transportNs = newTransport->pad()->ns();
                        for (const auto &name : beforeGroup.contents) {
                            Application *member = nullptr;
                            for (auto it = contentList.cbegin(); it != contentList.cend(); ++it) {
                                if (it.key().first != name || !it.value() || it.value()->state() >= State::Finishing)
                                    continue;
                                if (member) {
                                    share = false;
                                    break;
                                }
                                member = it.value();
                            }
                            if (!share || !member || !member->allowsSharedTransport()
                                || member->transportReplaceAwaitingAck() || member->transportReplaceInProgress()) {
                                share = false;
                                break;
                            }
                            const auto transport = member->transport();
                            if (!transport || !transport->pad() || !transport->supportsSharedTransport()
                                || transport->pad()->ns() != transportNs
                                || !extensionApp->canShareTransport(transport)) {
                                share = false;
                                break;
                            }
                        }
                    }

                    if (share && outgoingGroupExtension) {
                        // The extension has not crossed the sending boundary.
                        // Preserve the local application but rebuild its transport
                        // against the topology resulting from the remote offer.
                        const auto key = outgoingGroupExtension->content;
                        QPointer<Application> local(contentList.value(key));
                        if (!local || !local->retriesContentAdd() || local->state() > State::ApprovedToSend) {
                            qDeleteAll(apps);
                            lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel,
                                                       Stanza::Error::ErrorCond::UnexpectedRequest);
                            ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                            return false;
                        }
                        deferredContentAdds.insert(key, true);
                        rollbackOutgoingGroupExtension();
                        if (!session)
                            return true;
                        if (!local || !local->suspendUnsentContentAdd()) {
                            if (local && local->state() < State::Finishing)
                                local->remove(Reason::FailedTransport, QStringLiteral("Unable to defer local content-add"));
                            if (!session)
                                return true;
                        }
                    }
                    if (share) {
                        incomingGroupExtension
                            = PendingGroupExtension { ContentKey { groupChange->addedName, remoteRole },
                                                      negotiatedGroups,
                                                      ActiveGroupExtension::extended(negotiatedGroups, *groupChange),
                                                      ++nextGroupExtensionId, newTransport };
                    } else {
                        QDomElement rejectedContent;
                        for (auto ce = jingleEl.firstChildElement(QLatin1String("content")); !ce.isNull();
                             ce      = ce.nextSiblingElement(QLatin1String("content"))) {
                            ContentBase cb(ce);
                            if (cb.isValid() && cb.name == groupChange->addedName && cb.creator == remoteRole) {
                                rejectedContent = manager->client()->doc()->importNode(ce, true).toElement();
                                break;
                            }
                        }
                        if (rejectedContent.isNull()) {
                            qDeleteAll(apps);
                            lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                            XMPP::Stanza::Error::ErrorCond::BadRequest);
                            return false;
                        }

                        apps.removeOne(extensionApp);
                        delete extensionApp;

                        auto existing = outgoingUpdates.find(Action::ContentReject);
                        if (existing == outgoingUpdates.end()) {
                            QList<QDomElement> extensionRejects { rejectedContent };
                            extensionRejects += Reason(Reason::IncompatibleParameters).toXml(manager->client()->doc());
                            outgoingUpdates.insert(Action::ContentReject,
                                                   OutgoingUpdate { extensionRejects, OutgoingUpdateCB() });
                        } else {
                            auto     &elements = std::get<0>(existing.value());
                            qsizetype pos      = elements.size();
                            if (!elements.isEmpty()
                                && (elements.last().localName().isEmpty() ? elements.last().tagName()
                                                                          : elements.last().localName())
                                    == QLatin1String("reason"))
                                --pos;
                            elements.insert(pos, rejectedContent);
                        }
                    }
                }
            }

            if (apps.size()) {
                for (auto app : std::as_const(apps)) {
                    addAndInitContent(remoteRole, app); // TODO check conflicts
                }
                QTimer::singleShot(0, q, [this]() { emit q->newContentReceived(); });
            }
            contentAddsAwaitingWinner.clear();
            planStep();

            return true;
        }

        bool handleIncomingContentRemove(const QDomElement &jingleEl, bool rejected = false)
        {
            struct Removal {
                QPointer<Application> application;
                ContentKey            key;
            };

            QList<Removal>      toRemove;
            QSet<Application *> seen;
            QString             contentTag(QStringLiteral("content"));
            for (QDomElement ce = jingleEl.firstChildElement(contentTag); !ce.isNull();
                 ce             = ce.nextSiblingElement(contentTag)) {
                ContentBase cb(ce);
                if ((!ce.namespaceURI().isEmpty() && ce.namespaceURI() != NS) || !cb.isValid()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                const ContentKey key { cb.name, cb.creator };
                Application     *app = contentList.value(key);
                if (rejected && app
                    && (app->creator() != role || app->flags().testFlag(Application::InitialApplication)
                        || (app->state() != State::Pending && app->state() != State::Unacked))) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::UnexpectedRequest);
                    ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                    return false;
                }
                if (app && !seen.contains(app)) {
                    seen.insert(app);
                    toRemove.append(Removal { QPointer<Application>(app), key });
                }
            }

            auto   reasonEl = jingleEl.firstChildElement(QString::fromLatin1("reason"));
            Reason reason = reasonEl.isNull() ? Reason(rejected ? Reason::Decline : Reason::Success) : Reason(reasonEl);
            QPointer<Session> session(q);

            for (const auto &entry : std::as_const(toRemove)) {
                if (!session)
                    return true;

                auto app = entry.application;
                if (!app || contentList.value(entry.key) != app.data())
                    continue;

                retireContentGrouping(entry.key);

                // Detach before invoking transport/application callbacks. Those
                // callbacks are allowed to synchronously tear down the owning
                // call and delete Session. A detached application remains this
                // handler's responsibility until it is explicitly deleted.
                signalingContent.remove(app.data());
                initialIncomingUnacceptedContent.removeAll(app.data());
                contentList.remove(entry.key);
                trackedApplications.removeAll(entry.application.data());

                const auto transport = app->transport();
                if (transport) {
                    transport->disconnect(app.data());
                    transport->stop();
                }

                if (!session) {
                    if (app)
                        delete app.data();
                    return true;
                }
                if (!app)
                    continue;

                app->incomingRemove(reason);

                if (!session) {
                    if (app)
                        delete app.data();
                    return true;
                }
                if (app)
                    delete app.data();

                // QObject destruction is another reentrant boundary: external
                // call owners may dispose of the Session when the last RTP content
                // disappears.
                if (!session)
                    return true;
            }

            if (!session)
                return true;
            if (!hasUnfinishedApplications())
                terminateReason = reason;

            planStep();
            return true;
        }

        bool handleIncomingSessionTerminate(const QDomElement &jingleEl)
        {
            terminateReason = Reason(jingleEl.firstChildElement(QString::fromLatin1("reason")));
            setSessionFinished();
            return true;
        }

        struct GuardedContent {
            QPointer<Application> application;
            ContentKey            key;
        };

        QList<GuardedContent> snapshotContents(const QList<Application *> &apps) const
        {
            QList<GuardedContent> guarded;
            guarded.reserve(apps.size());
            for (auto app : apps) {
                if (app)
                    guarded.append(GuardedContent { QPointer<Application>(app),
                                                    ContentKey { app->contentName(), app->creator() } });
            }
            return guarded;
        }

        void startAcceptedContents(QList<GuardedContent> guardedApps, bool notifyActivated = false)
        {
            if (guardedApps.isEmpty())
                return;
            // JTPush must send the acceptance IQ result before start() can send
            // transport traffic (in particular IBB <open/>, XEP-0261 section 2.1).
            QTimer::singleShot(
                0, q, [this, session = QPointer<Session>(q), guardedApps = std::move(guardedApps), notifyActivated]() {
                    for (const auto &entry : guardedApps) {
                        if (!session || state != State::Active)
                            return;
                        const auto app = entry.application;
                        if (!app || contentList.value(entry.key) != app.data() || app->state() != State::Accepted)
                            continue;

                        app->start();

                        // A callback may remove this content without cancelling
                        // the Session. Other accepted contents must still start.
                        if (!session || state != State::Active)
                            return;
                    }
                    if (contentList.isEmpty()) {
                        q->terminate(Reason::Success);
                        return;
                    }
                    if (notifyActivated) {
                        // Recheck the whole snapshot: a later start callback may
                        // have removed an earlier application. Never activate on
                        // behalf of a replacement object with the same content key.
                        for (const auto &entry : guardedApps) {
                            const auto app = entry.application;
                            if (app && contentList.value(entry.key) == app.data() && app->state() < State::Finishing) {
                                emit q->activated();
                                return;
                            }
                        }
                    }
                });
        }

        bool handleIncomingSessionAccept(const QDomElement &jingleEl)
        {
            auto peerGroups = Session::parseGroupings(jingleEl);
            if (!peerGroups || !Session::validBundleAnswer(sentInitialGroups, *peerGroups)) {
                lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                return false;
            }
            bool                 parsed;
            QList<Application *> apps;

            QPointer<Session> sessionGuard(q);
            std::tie(parsed, apps) = parseContentAcceptList(jingleEl);
            if (!sessionGuard)
                return true;
            if (!parsed) {
                lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                XMPP::Stanza::Error::ErrorCond::BadRequest);
                return false;
            }

            // Snapshot every parser result before the first external callback.
            // Raw Application pointers returned by the parser are not stable:
            // stopping one omitted transport may synchronously delete a sibling,
            // an accepted content, or the Session itself.
            auto                guardedAccepted = snapshotContents(apps);
            QSet<Application *> accepted;
            for (const auto &entry : std::as_const(guardedAccepted)) {
                if (entry.application)
                    accepted.insert(entry.application.data());
            }

            QList<GuardedContent> omitted;
            for (auto it = contentList.cbegin(); it != contentList.cend(); ++it) {
                auto app = it.value();
                if (app->creator() == role && app->flags().testFlag(Application::InitialApplication)
                    && app->state() == State::Pending && !accepted.contains(app)) {
                    omitted.append(GuardedContent { QPointer<Application>(app), it.key() });
                }
            }

            if (!omitted.isEmpty() && guardedAccepted.isEmpty()) {
                lastError
                    = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::UnexpectedRequest);
                ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                return false;
            }

            QPointer<Session> session(q);
            const State       negotiationState = state;
            const Reason omittedReason(Reason::Decline, QStringLiteral("Initial content was not accepted by peer"));

            for (const auto &entry : std::as_const(omitted)) {
                if (!session)
                    return true;
                if (state != negotiationState)
                    return true; // a reentrant cancellation/termination wins

                auto application = entry.application;
                if (!application || contentList.value(entry.key) != application.data())
                    continue; // a previous callback already disposed of this sibling

                // Detach before invoking any external code. From this point the
                // current application is no longer owned by contentList, so this
                // scope must delete it even if the Session disappears.
                signalingContent.remove(application.data());
                initialIncomingUnacceptedContent.removeAll(application.data());
                contentList.remove(entry.key);
                trackedApplications.removeAll(entry.application.data());

                const auto transport = application->transport();
                if (transport) {
                    transport->disconnect(application.data());
                    transport->stop();
                }

                if (!session) {
                    if (application)
                        delete application.data();
                    return true;
                }
                if (state != negotiationState) {
                    if (application)
                        delete application.data();
                    return true;
                }
                if (!application)
                    continue;

                application->incomingRemove(omittedReason);

                if (!session) {
                    if (application)
                        delete application.data();
                    return true;
                }
                if (state != negotiationState) {
                    if (application)
                        delete application.data();
                    return true;
                }
                if (application)
                    delete application.data();

                // Application destruction may itself synchronously dispose of
                // the Session or change its state through connected callbacks.
                if (!session)
                    return true;
                if (state != negotiationState)
                    return true;
            }

            if (!session)
                return true;
            if (state != negotiationState)
                return true;

            // Every accepted application must still be the same object under
            // the snapshotted key before committing Active. If an omitted-content
            // callback invalidated one, acknowledge the peer's stanza but locally
            // terminate instead of resurrecting a broken negotiation.
            for (const auto &entry : std::as_const(guardedAccepted)) {
                const auto application = entry.application;
                if (!application || contentList.value(entry.key) != application.data()
                    || application->state() != State::Accepted) {
                    q->terminate(Reason::Decline, QStringLiteral("Accepted content disappeared during session-accept"));
                    return true;
                }
            }

            remoteGroups = *peerGroups;
            publishNegotiatedGroups(*peerGroups);
            // Session acceptance completes signaling, not transport connectivity.
            state = State::Active;
            startAcceptedContents(std::move(guardedAccepted), true);
            planStep();

            return true;
        }

        bool handleIncomingContentAccept(const QDomElement &jingleEl)
        {
            QSet<ContentKey> answered;
            for (auto ce = jingleEl.firstChildElement(QStringLiteral("content")); !ce.isNull();
                 ce      = ce.nextSiblingElement(QStringLiteral("content"))) {
                const ContentBase cb(ce);
                if (!cb.isValid()) {
                    lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                answered.insert(ContentKey { cb.name, cb.creator });
            }
            const auto pending          = outgoingGroupExtension;
            const bool answersExtension = pending && answered.contains(pending->content);
            const auto peerGroups       = parseCurrentGroupings(jingleEl);
            if (!peerGroups) {
                lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                return false;
            }
            const auto change = ActiveGroupExtension::classify(
                negotiatedGroups, *peerGroups,
                answersExtension ? QSet<QString> { pending->content.first } : QSet<QString> {});
            if ((answersExtension
                 && (change.kind != ActiveGroupExtension::Kind::Extension
                     || !sameGroupings(ActiveGroupExtension::extended(negotiatedGroups, change), pending->offer)))
                || (!answersExtension && change.kind != ActiveGroupExtension::Kind::Unchanged)) {
                // An IQ error refuses this malformed answer. It does not decide
                // the outstanding offer; a corrected answer or content-reject
                // can still complete that transaction without re-preparing ICE.
                lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                return false;
            }

            bool                 parsed;
            QList<Application *> apps;
            QPointer<Session>    sessionGuard(q);
            std::tie(parsed, apps) = parseContentAcceptList(jingleEl);
            if (!sessionGuard)
                return true;
            if (!parsed)
                return false;

            if (answersExtension && outgoingGroupExtension && outgoingGroupExtension->id == pending->id) {
                if (!commitOutgoingGroupExtension(pending->offer)) {
                    rollbackOutgoingGroupExtension();
                    QPointer<Application> app(contentList.value(pending->content));
                    QTimer::singleShot(0, q, [app]() {
                        if (app && app->state() < State::Finishing)
                            app->remove(Reason::FailedTransport, QStringLiteral("BUNDLE membership could not commit"));
                    });
                    lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
            }

            auto guardedApps = snapshotContents(apps);
            if (!guardedApps.isEmpty() && state == State::Active)
                startAcceptedContents(std::move(guardedApps));
            planStep();

            return true;
        }

        // Prepared state belongs to this incoming IQ, never a mutable Session slot.
        // Validation precedes arbitration; advisory selection from a losing batch
        // happens only after its reply. Every provider callback is a lifetime boundary.
        bool handleIncomingTransportReplace(const QDomElement &jingleEl, std::function<void()> *afterReply)
        {
            struct ValidatedTransportReplace {
                QPointer<Application> application;
                ContentKey            key;
                QPointer<Transport>   current;
                quint64               generation;
                QPointer<Transport>   incoming;
                QDomElement           content;
            };
            QPointer<Session>                  session(q);
            QVector<ValidatedTransportReplace> passed;
            QSet<ContentKey>                   toReject;
            QSet<ContentKey>                   seen;
            QString                            contentTag(QStringLiteral("content"));
            auto                               isCurrent = [session](const ValidatedTransportReplace &entry) {
                auto app       = entry.application;
                auto transport = entry.current;
                return session && session->state() < State::Finishing && app && app->state() < State::Finishing
                    && session->content(entry.key.first, entry.key.second) == app.data() && transport
                    && app->transport() == transport && app->transportReplaceGeneration() == entry.generation;
            };
            for (QDomElement ce = jingleEl.firstChildElement(contentTag); !ce.isNull();
                 ce             = ce.nextSiblingElement(contentTag)) {
                ContentBase cb(ce);
                if (!cb.isValid()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                const ContentKey key { cb.name, cb.creator };
                if (seen.contains(key)) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                seen.insert(key);
                if (seen.size() > 64) {
                    lastError
                        = Stanza::Error(Stanza::Error::ErrorType::Wait, Stanza::Error::ErrorCond::ResourceConstraint);
                    return false;
                }
                const auto transportEl = ce.firstChildElement(QStringLiteral("transport"));
                if (transportEl.isNull() || transportEl.namespaceURI().isEmpty()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }

                Application *app = contentList.value(key);
                if (!app || !app->transport() || app->state() >= State::Finishing
                    || (app->creator() == role && app->state() <= State::Unacked)) {
                    qDebug("not existing app or inaporpriate app state");
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::ItemNotFound);
                    return false;
                }

                passed.append(ValidatedTransportReplace { QPointer<Application>(app),
                                                          key,
                                                          app->transport(),
                                                          app->transportReplaceGeneration(),
                                                          {},
                                                          ce.cloneNode(true).toElement() });
            }

            if (seen.isEmpty()) {
                lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                XMPP::Stanza::Error::ErrorCond::BadRequest);
                return false;
            }

            for (const auto &key : seen) {
                for (const auto *pending : { &outgoingGroupExtension, &incomingGroupExtension }) {
                    if (!*pending)
                        continue;
                    for (const auto &group : (*pending)->offer) {
                        if (group.semantics == QLatin1String("BUNDLE")
                            && group.contents.contains((*pending)->content.first)
                            && group.contents.contains(key.first)) {
                            lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel,
                                                      Stanza::Error::ErrorCond::UnexpectedRequest);
                            ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                            return false;
                        }
                    }
                }
            }
            const auto &negotiatedGroups = this->negotiatedGroups;
            if (!GroupNegotiation::replacementBatchPreservesBundles(negotiatedGroups, seen)) {
                lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                XMPP::Stanza::Error::ErrorCond::UnexpectedRequest);
                ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                return false;
            }

            // Instantiate only detached incoming transports. update() is still a
            // provider callback, not a pure parse: never retain raw owner pointers
            // across it, and do not mutate current transports during this pass.
            // Incoming transports not installed by setTransport() are released after the
            // reply, including those kept only as tie-break selection hints.
            auto releaser = std::make_shared<TransportReleaser>();
            for (auto &entry : passed) {
                bool              parsed;
                Reason::Condition reason;
                std::tie(parsed, reason, entry.incoming) = parseIncomingTransport(entry.content);
                releaser->transports.append(entry.incoming);
                if (!session)
                    return false;
                if (!parsed) {
                    lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                if (reason)
                    entry.incoming.clear(); // valid but unsupported: reject this content, not the entire IQ
            }

            const auto resolution = q->tieBreaker()->resolveIncoming(Action::TransportReplace, jingleEl);
            if (!session)
                return false;
            if (resolution.error) {
                lastError = resolution.error;
                return false;
            }
            const bool       doTieBreak = resolution.solution == TieBreaker::Solution::Break;
            QSet<ContentKey> competing;
            if (doTieBreak) {
                for (auto el = resolution.localData.firstChildElement(contentTag); !el.isNull();
                     el      = el.nextSiblingElement(contentTag)) {
                    const ContentBase content(el);
                    competing.insert(ContentKey { content.name, content.creator });
                }
            }

            QVector<ValidatedTransportReplace> eligible;
            for (const auto &entry : std::as_const(passed)) {
                if (doTieBreak && competing.contains(entry.key))
                    continue;
                if (!entry.incoming || !isCurrent(entry)) {
                    toReject.insert(entry.key);
                    continue;
                }
                auto       app        = entry.application;
                const bool canReplace = app->transportSelector()->canReplace(entry.current, entry.incoming);
                if (!session)
                    return false;
                if (!isCurrent(entry) || !canReplace) {
                    toReject.insert(entry.key);
                    continue;
                }
                const bool enabled = app->isTransportReplaceEnabled();
                if (!session)
                    return false;
                if (!isCurrent(entry) || !enabled) {
                    toReject.insert(entry.key);
                    continue;
                }
                eligible.append(entry);
            }

            QSet<ContentKey> eligibleKeys;
            for (const auto &entry : std::as_const(eligible))
                eligibleKeys.insert(entry.key);
            if (!GroupNegotiation::replacementBatchPreservesBundles(negotiatedGroups, eligibleKeys)) {
                lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                XMPP::Stanza::Error::ErrorCond::UnexpectedRequest);
                ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                return false;
            }

            // No remote installation on Break. Keep only validated sibling hints
            // and revalidate them once again after sending the error stanza.
            auto finish = [session, isCurrent, entries = eligible, doTieBreak, id = resolution.id, releaser]() {
                if (!session)
                    return;
                if (doTieBreak) {
                    for (const auto &entry : entries) {
                        if (!isCurrent(entry))
                            continue;
                        const auto current = entry.current;
                        if (current->creator() == session->role() && current->state() < State::Unacked)
                            continue;
                        entry.application->selectNextTransport(entry.incoming);
                    }
                }
                if (session)
                    session->tieBreaker()->incomingFinished(
                        id, doTieBreak ? TieBreaker::RemoteResult::Rejected : TieBreaker::RemoteResult::Applied);
            };

            if (doTieBreak) {
                lastError = ErrorUtil::makeTieBreak(*manager->client()->doc());
            } else {
                for (const auto &entry : std::as_const(eligible)) {
                    if (!isCurrent(entry) || !entry.application->setTransport(entry.incoming))
                        toReject.insert(entry.key);
                    if (!session)
                        return false;
                }

                if (toReject.size()) {
                    QList<QDomElement> rejectImported;
                    for (const auto &entry : std::as_const(passed)) {
                        if (toReject.contains(entry.key) && entry.application
                            && entry.application->state() < State::Finishing
                            && contentList.value(entry.key) == entry.application.data())
                            rejectImported.append(
                                manager->client()->doc()->importNode(entry.content, true).toElement());
                    }
                    if (!rejectImported.isEmpty())
                        outgoingUpdates.insert(Action::TransportReject,
                                               OutgoingUpdate { rejectImported, OutgoingUpdateCB() });
                }
                planStep();
            }
            if (afterReply)
                *afterReply = std::move(finish);
            else
                finish(); // direct handler callers have no wire reply; production JTPush always supplies the hook
            return !doTieBreak;
        }

        // transport-accept is an acknowledgement of a transport-replace signaling
        // transaction, not merely a transport state update. First validate identities
        // and prepare every payload without live mutation. Only a completely prepared
        // batch is allowed to enter the reentrant commit pass.
        bool handleIncomingTransportAccept(const QDomElement &jingleEl)
        {
            struct ValidatedTransportAccept {
                QPointer<Application>        application;
                ContentKey                   key;
                QPointer<Transport>          current;
                quint64                      generation = 0;
                QDomElement                  transport;
                Transport::PreparedUpdatePtr prepared;
            };
            QString                               contentTag(QStringLiteral("content"));
            std::vector<ValidatedTransportAccept> updates;
            QSet<ContentKey>                      seen;
            for (QDomElement ce = jingleEl.firstChildElement(contentTag); !ce.isNull();
                 ce             = ce.nextSiblingElement(contentTag)) {
                ContentBase cb(ce);
                auto        transportEl = ce.firstChildElement(QString::fromLatin1("transport"));
                QString     transportNS = transportEl.namespaceURI();
                if (!cb.isValid() || transportEl.isNull() || transportNS.isEmpty()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                const ContentKey key { cb.name, cb.creator };
                if (seen.contains(key)) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                seen.insert(key);

                Application *app = contentList.value(key);
                if (!app || !app->transport() || app->transport()->creator() != role
                    || app->transport()->state() < State::ApprovedToSend
                    || app->transport()->state() >= State::Finishing || transportNS != app->transport()->pad()->ns()) {
                    // Ignore an acknowledgement that cannot belong to a live,
                    // locally proposed transport. Transport::State is not the
                    // transport-replace IQ lifetime: ICE may remain
                    // ApprovedToSend after the replacement IQ is acknowledged.
                    qInfo("ignore out of order transport-accept");
                    continue;
                }
                if (!app->transportReplaceInProgress()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                updates.push_back(ValidatedTransportAccept { QPointer<Application>(app),
                                                             key,
                                                             app->transport(),
                                                             app->transportReplaceGeneration(),
                                                             transportEl,
                                                             {} });
            }

            if (seen.isEmpty()) {
                lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                XMPP::Stanza::Error::ErrorCond::BadRequest);
                return false;
            }

            auto setPrepareError = [this](const Transport::PrepareUpdateResult &result) {
                if (result.error) {
                    lastError = *result.error;
                    return;
                }
                const auto condition = result.status == Transport::PrepareUpdateStatus::Unsupported
                    ? XMPP::Stanza::Error::ErrorCond::FeatureNotImplemented
                    : XMPP::Stanza::Error::ErrorCond::BadRequest;
                lastError            = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel, condition);
            };

            QPointer<Session> session(q);

            // Pure preparation pass. A provider that has not implemented staged
            // updates fails closed; falling back to update() here would reintroduce
            // the partial-commit bug this boundary exists to prevent.
            for (auto &entry : updates) {
                if (!session)
                    return true;
                auto app              = entry.application;
                auto currentTransport = entry.current;
                if (!app || contentList.value(entry.key) != app.data() || !currentTransport
                    || app->transport() != currentTransport || app->transportReplaceGeneration() != entry.generation
                    || !app->transportReplaceInProgress())
                    continue;

                auto prepared = currentTransport->prepareUpdate(entry.transport);
                if (!session)
                    return true;
                if (!prepared) {
                    setPrepareError(prepared);
                    return false;
                }
                entry.prepared = std::move(prepared.update);
            }

            // Commit is intentionally a separate pass. Each commit may reenter and
            // remove/supersede later siblings, so recheck key, transport and generation
            // immediately before applying the owned value.
            for (auto &entry : updates) {
                if (!session)
                    return true;
                if (!entry.prepared)
                    continue;
                auto app              = entry.application;
                auto currentTransport = entry.current;
                if (!app || contentList.value(entry.key) != app.data() || !currentTransport
                    || app->transport() != currentTransport || app->transportReplaceGeneration() != entry.generation
                    || !app->transportReplaceInProgress())
                    continue;

                if (!app->incomingTransportAccept(std::move(entry.prepared))) {
                    if (!session)
                        return true;
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
            }

            if (!session)
                return true;
            planStep();
            return true;
        }

        // A peer transport-reject is valid only for a local replacement already in
        // PendingTransportReplace::InProgress. Validate the complete batch before
        // selecting any fallback. selectNextTransport() and selector callbacks may be
        // reentrant, so each second-pass entry is tied to the Application/key/transport
        // snapshot that was validated in the first pass.
        bool handleIncomingTransportReject(const QDomElement &jingleEl)
        {
            struct ValidatedTransportReject {
                QPointer<Application> application;
                ContentKey            key;
                QPointer<Transport>   current;
            };
            QVector<ValidatedTransportReject> updates;
            QSet<ContentKey>                  seen;
            for (auto ce = jingleEl.firstChildElement(QStringLiteral("content")); !ce.isNull();
                 ce      = ce.nextSiblingElement(QStringLiteral("content"))) {
                ContentBase cb(ce);
                auto        transportEl = ce.firstChildElement(QStringLiteral("transport"));
                if (!cb.isValid() || transportEl.isNull() || transportEl.namespaceURI().isEmpty()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                const ContentKey key { cb.name, cb.creator };
                if (seen.contains(key)) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                seen.insert(key);

                auto app = contentList.value(key);
                if (!app || !app->transport() || !app->transport()->isLocal() || !app->transportReplaceInProgress()
                    || transportEl.namespaceURI() != app->transport()->pad()->ns()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::UnexpectedRequest);
                    ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                    return false;
                }
                updates.append(ValidatedTransportReject { QPointer<Application>(app), key, app->transport() });
            }

            if (updates.isEmpty()) {
                lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                XMPP::Stanza::Error::ErrorCond::BadRequest);
                return false;
            }

            QPointer<Session> session(q);
            for (const auto &entry : std::as_const(updates)) {
                if (!session)
                    return true;
                auto app              = entry.application;
                auto currentTransport = entry.current;
                if (!app || contentList.value(entry.key) != app.data() || !currentTransport
                    || app->transport() != currentTransport)
                    continue; // superseded or removed by a previous reentrant callback

                if (!app->incomingTransportReject()) {
                    if (!session)
                        return true;
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::UnexpectedRequest);
                    ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                    return false;
                }
            }
            if (!session)
                return true;
            planStep();
            return true;
        }
        bool handleIncomingContentModify(const QDomElement &jingleEl)
        {
            QList<QPair<QPointer<Application>, Origin>> updates;
            QSet<Application *>                         seen;
            for (auto ce = jingleEl.firstChildElement(); !ce.isNull(); ce = ce.nextSiblingElement()) {
                const auto name = ce.localName().isEmpty() ? ce.tagName() : ce.localName();
                if (name != QLatin1String("content") || ce.namespaceURI() != jingleEl.namespaceURI())
                    continue;
                ContentBase cb(ce);
                if (!cb.isValid() || !ce.firstChildElement().isNull()) {
                    lastError = Stanza::Error(Stanza::Error::ErrorType::Modify, Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                auto app = contentList.value(ContentKey { cb.name, cb.creator });
                if (state >= State::Finishing || !app || app->state() >= State::Finishing
                    || (app->isLocal() && app->state() < State::Unacked) || seen.contains(app)) {
                    lastError
                        = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::UnexpectedRequest);
                    ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                    return false;
                }
                if (!app->supportsContentModify()) {
                    lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel,
                                              Stanza::Error::ErrorCond::FeatureNotImplemented);
                    return false;
                }
                seen.insert(app);
                updates.append(qMakePair(QPointer<Application>(app), cb.senders));
            }
            if (updates.isEmpty()) {
                lastError = Stanza::Error(Stanza::Error::ErrorType::Modify, Stanza::Error::ErrorCond::BadRequest);
                return false;
            }
            // Validate the entire batch before notifying applications. A notification
            // may synchronously remove another content or even destroy the session.
            QPointer<Session> session(q);
            for (const auto &update : updates) {
                if (!session)
                    return true;
                if (update.first && update.first->state() < State::Finishing)
                    update.first->incomingContentModify(update.second);
            }
            return true;
        }

        bool handleIncomingDescriptionInfo(const QDomElement &jingleEl)
        {
            QList<QPair<QPointer<Application>, QDomElement>> updates;
            QSet<Application *>                              seen;
            for (auto ce = jingleEl.firstChildElement(QStringLiteral("content")); !ce.isNull();
                 ce      = ce.nextSiblingElement(QStringLiteral("content"))) {
                ContentBase cb(ce);
                auto        description = ce.firstChildElement(QStringLiteral("description"));
                auto        app         = contentList.value(ContentKey { cb.name, cb.creator });
                if (!cb.isValid() || description.isNull()
                    || !description.nextSiblingElement(QStringLiteral("description")).isNull()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Modify,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                if (!app || app->state() >= State::Finishing || seen.contains(app)) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::UnexpectedRequest);
                    ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::OutOfOrder);
                    return false;
                }
                if (description.namespaceURI() != app->pad()->ns()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::FeatureNotImplemented);
                    ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::UnsupportedInfo);
                    return false;
                }
                seen.insert(app);
                updates.append(qMakePair(QPointer<Application>(app), description));
            }
            if (updates.isEmpty()) {
                lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Modify,
                                                XMPP::Stanza::Error::ErrorCond::BadRequest);
                return false;
            }
            for (const auto &update : updates) {
                if (!update.first || !update.first->incomingDescriptionInfo(update.second)) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::FeatureNotImplemented);
                    ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::UnsupportedInfo);
                    return false;
                }
            }
            return true;
        }

        bool handleIncomingSessionInfo(const QDomElement &jingleEl)
        {
            ApplicationManagerPad *destination = nullptr;
            bool                   hasElements = false;
            for (QDomElement child = jingleEl.firstChildElement(); !child.isNull();
                 child             = child.nextSiblingElement()) {
                hasElements                  = true;
                ApplicationManagerPad *owner = nullptr;
                for (const auto &pad : std::as_const(applicationPads)) {
                    if (pad && pad->sessionInfoNamespaces().contains(child.namespaceURI())) {
                        if (owner && owner != pad) {
                            owner = nullptr; // ambiguous namespace ownership
                            break;
                        }
                        owner = pad;
                    }
                }
                if (!owner || (destination && destination != owner)) {
                    lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel,
                                              Stanza::Error::ErrorCond::FeatureNotImplemented);
                    ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::UnsupportedInfo);
                    return false;
                }
                destination = owner;
            }
            if (!hasElements && state >= State::ApprovedToSend) {
                return true;
            }
            if (destination) {
                QPointer<Session> guard(q);
                const bool        handled = destination->incomingSessionInfo(jingleEl);
                if (handled || !guard)
                    return handled;
            }
            lastError
                = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::FeatureNotImplemented);
            ErrorUtil::fill(jingleEl.ownerDocument(), *lastError, ErrorUtil::UnsupportedInfo);
            return false;
        }

        bool handleIncomingTransportInfo(const QDomElement &jingleEl)
        {
            struct ValidatedTransportInfo {
                QPointer<Application>        application;
                ContentKey                   key;
                QPointer<Transport>          current;
                quint64                      generation = 0;
                QDomElement                  transport;
                Transport::PreparedUpdatePtr prepared;
            };

            QString                             contentTag(QStringLiteral("content"));
            std::vector<ValidatedTransportInfo> updates;
            QSet<ContentKey>                    seen;
            for (QDomElement ce = jingleEl.firstChildElement(contentTag); !ce.isNull();
                 ce             = ce.nextSiblingElement(contentTag)) {
                Application     *app = nullptr;
                ContentBase      cb(ce);
                const ContentKey key { cb.name, cb.creator };
                if (!cb.isValid() || seen.contains(key) || !(app = q->content(cb.name, cb.creator))
                    || app->state() >= State::Finishing || !app->transport()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                seen.insert(key);

                auto tel = ce.firstChildElement(QStringLiteral("transport"));
                if (tel.isNull() || tel.namespaceURI() != app->transport()->pad()->ns()) {
                    lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                                    XMPP::Stanza::Error::ErrorCond::BadRequest);
                    return false;
                }
                updates.push_back(ValidatedTransportInfo {
                    QPointer<Application>(app), key, app->transport(), app->transportReplaceGeneration(), tel, {} });
            }

            auto setPrepareError = [this](const Transport::PrepareUpdateResult &result) {
                if (result.error) {
                    lastError = *result.error;
                    return;
                }
                const auto condition = result.status == Transport::PrepareUpdateStatus::Unsupported
                    ? XMPP::Stanza::Error::ErrorCond::FeatureNotImplemented
                    : XMPP::Stanza::Error::ErrorCond::BadRequest;
                lastError            = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel, condition);
            };

            QPointer<Session> session(q);
            for (auto &entry : updates) {
                if (!session)
                    return true;
                auto app              = entry.application;
                auto currentTransport = entry.current;
                if (!app || contentList.value(entry.key) != app.data() || app->state() >= State::Finishing
                    || !currentTransport || app->transport() != currentTransport
                    || app->transportReplaceGeneration() != entry.generation)
                    continue;

                auto prepared = currentTransport->prepareUpdate(entry.transport);
                if (!session)
                    return true;
                if (!prepared) {
                    setPrepareError(prepared);
                    return false;
                }
                entry.prepared = std::move(prepared.update);
            }

            for (auto &entry : updates) {
                if (!session)
                    return true;
                if (!entry.prepared)
                    continue;
                auto app              = entry.application;
                auto currentTransport = entry.current;
                if (!app || contentList.value(entry.key) != app.data() || app->state() >= State::Finishing
                    || !currentTransport || app->transport() != currentTransport
                    || app->transportReplaceGeneration() != entry.generation)
                    continue; // superseded by an earlier reentrant sibling commit

                if (!currentTransport->commitPreparedUpdate(std::move(entry.prepared))) {
                    if (!session)
                        return true;
                    lastError = currentTransport->lastError();
                    return false; // runtime failure should trigger transport replace
                }
            }

            return true;
        }
    };

    Session::Session(Manager *manager, const Jid &peer, Origin role) : QObject(manager), d(new Private)
    {
        d->q                              = this;
        d->role                           = role;
        d->manager                        = manager;
        d->otherParty                     = peer;
        // Remember the route even if we leave during asynchronous preparation.
        d->mucPeer                        = !manager->client()->groupChatNick(peer.domain(), peer.node()).isEmpty();
        d->groupingAllowed                = checkPeerCaps(QLatin1String("urn:ietf:rfc:5888"));
        d->contentAddTieBreakRegistration = tieBreaker_.registerResolver(Action::ContentAdd, &d->contentAddTieBreak);
        d->stepTimer.setSingleShot(true);
        d->stepTimer.setInterval(0);
        connect(&d->stepTimer, &QTimer::timeout, this, [this]() { d->doStep(); });
        connect(manager->client(), &Client::disconnected, this, &Session::shutdown);
        d->peerUnavailableTimer.setParent(this);
        d->peerUnavailableTimer.setObjectName(QStringLiteral("jinglePeerUnavailableTimer"));
        d->peerUnavailableTimer.setSingleShot(true);
        d->peerUnavailableTimer.setInterval(10000); // XEP-0166 section 6.7: 5-10 seconds without incoming activity.
        connect(manager->client(), &Client::presenceReceived, this, [this](const Jid &jid, const Status &status) {
            if (d->state == State::Finished || !jid.compare(d->otherParty, true))
                return;
            d->peerAvailable = status.isAvailable();
            // Online presence alone does not prove that the peer retained this SID.
            // Keep the deadline until actual session/transport activity confirms it.
            if (d->peerAvailable || d->peerUnavailableTimer.isActive())
                return;
            qInfo("jingle sid=%s peer unavailable; waiting for incoming activity", qUtf8Printable(d->sid));
            d->peerUnavailableTimer.start();
        });
        connect(&d->peerUnavailableTimer, &QTimer::timeout, this, [this]() {
            if (d->state == State::Finished)
                return;
            qInfo("jingle sid=%s ending locally: offline peer has no incoming activity", qUtf8Printable(d->sid));
            d->terminateReason = Reason(Reason::ConnectivityError, QLatin1String("remote side disconnected"));
            // Set the terminal state before closing channels. No IQ is sent to
            // an unavailable resource, and late SCTP/IQ callbacks cannot send content-remove.
            d->setSessionFinished();
        });
    }

    void Session::noteIncomingActivity()
    {
        if (d->state == State::Finished || !d->peerUnavailableTimer.isActive())
            return;
        if (d->peerAvailable)
            d->peerUnavailableTimer.stop();
        else
            d->peerUnavailableTimer.start();
    }

    void Session::shutdown()
    {
        if (d->state == State::Finished)
            return;
        d->terminateReason = Reason(Reason::ConnectivityError, QLatin1String("local side disconnected"));
        d->setSessionFinished();
    }

    Session::~Session()
    {
        if (d->encryptionSession)
            d->encryptionSession->close();
        setParent(nullptr);
        d->manager->detachSession(this);
        d->state = State::Finished;
        d->stepTimer.stop();
        // Applications may consult both pads and transports while destructing.
        // Destroy application pads first, then transport pads, while d is still alive.
        while (auto raw = findChild<ApplicationManagerPad *>(QString(), Qt::FindDirectChildrenOnly)) {
            QPointer<ApplicationManagerPad> pad(raw);
            pad->destroyOwnedObjects();
            if (pad)
                delete pad.data();
        }
        while (auto raw = findChild<TransportManagerPad *>(QString(), Qt::FindDirectChildrenOnly)) {
            QPointer<TransportManagerPad> pad(raw);
            pad->destroyOwnedObjects();
            if (pad)
                delete pad.data();
        }
        qDebug("session %s destroyed", qPrintable(d->sid));
    }

    Manager *Session::manager() const { return d->manager; }
    State    Session::state() const { return d->state; }
    Jid      Session::me() const { return d->localParty; }
    Jid      Session::peer() const { return d->otherParty; }

    Jid Session::initiator() const
    {
        return d->role == Origin::Initiator ? d->manager->client()->jid() : d->otherParty;
    }

    Jid Session::responder() const
    {
        return d->role == Origin::Responder ? d->manager->client()->jid() : d->otherParty;
    }

    QString Session::sid() const { return d->sid; }

    Origin Session::role() const { return d->role; }

    Origin Session::peerRole() const { return negateOrigin(d->role); }

    Features Session::peerFeatures() const { return d->manager->client()->capsManager()->disco(peer()).features(); }

    Session::PeerAuthentication Session::peerAuthentication() const { return d->peerAuthentication; }

    void Session::setPeerAuthentication(const PeerAuthentication &authentication)
    {
        const auto &old = d->peerAuthentication;
        if (old.method == authentication.method && old.deviceId == authentication.deviceId
            && old.identityKey == authentication.identityKey && old.trustLevel == authentication.trustLevel)
            return;
        d->peerAuthentication = authentication;
        emit peerAuthenticationChanged();
    }

    void Session::setEncryptionPolicy(EncryptionPolicy policy)
    {
        if (d->state == State::Created)
            d->encryptionPolicy = policy;
    }

    EncryptionPolicy Session::encryptionPolicy() const { return d->encryptionPolicy; }

    bool Session::setEncryptionMethod(const QString &methodId)
    {
        if (d->encryptionMethodId == methodId)
            return methodId.isEmpty() || (d->encryptionSession && !d->encryptionSession->isClosing());
        if (d->state != State::Created)
            return false;

        if (d->encryptionSession) {
            d->encryptionSession->close();
            d->encryptionSession = nullptr;
        }
        d->encryptionMethodId = methodId;
        return methodId.isEmpty() || startEncryptionSession(methodId);
    }

    bool Session::ensureEncryptionMethod(const QString &methodId)
    {
        // A negotiated transport may bind an as yet unspecified method, but never replace a selected one.
        if (methodId.isEmpty() || d->state >= State::Finishing)
            return false;
        if (!d->encryptionMethodId.isEmpty())
            return d->encryptionMethodId == methodId && d->encryptionSession && !d->encryptionSession->isClosing();
        d->encryptionMethodId = methodId;
        return startEncryptionSession(methodId);
    }

    bool Session::startEncryptionSession(const QString &methodId)
    {
        auto *registry = d->manager->client()->encryptionManager();
        auto *method   = registry->method(methodId);
        if (!method || !method->capabilities().testFlag(EncryptionMethod::XmppStanza))
            return false;

        EncryptionContext context;
        context.recipients      = { peer() };
        const auto capabilities = method->capabilities()
            & EncryptionMethod::Capabilities(EncryptionMethod::XmppStanza | EncryptionMethod::DataStream);
        d->encryptionSession = registry->startSession(methodId, capabilities, context);
        return d->encryptionSession != nullptr;
    }

    QString Session::encryptionMethodId() const { return d->encryptionMethodId; }

    void Session::setPreferredEncryptionMethod(const QString &methodId)
    {
        if (d->state == State::Created)
            d->preferredEncryptionMethod = methodId;
    }

    QString Session::preferredEncryptionMethod() const { return d->preferredEncryptionMethod; }

    EncryptedSession *Session::encryptionSession() const { return d->encryptionSession; }

    bool Session::allowsEncryptionMethod(const QString &methodId) const
    {
        if (d->peerAuthentication.isValid() && d->peerAuthentication.method != methodId)
            return false;
        return d->encryptionMethodId.isEmpty() || (d->encryptionMethodId == methodId && d->encryptionSession);
    }

    bool Session::checkPeerCaps(const QString &ns) const
    {
        return d->manager->client()->capsManager()->disco(peer()).features().test(QStringList() << ns);
    }

    bool Session::isGroupingAllowed() const { return d->groupingAllowed; }

    void Session::setAutomaticGroupingEnabled(bool enabled)
    {
        if (d->automaticGroupingEnabled == enabled)
            return;
        d->automaticGroupingEnabled = enabled;
        if (d->state > State::ApprovedToSend || d->localGroupingsExplicit)
            return;
        if (!enabled && d->automaticGroupingsActive) {
            d->groups.clear();
            d->automaticGroupingsActive = false;
            d->needNotifyGroup          = true;
            return;
        }
        if (enabled)
            refreshAutomaticGroupings();
    }

    bool Session::automaticGroupingEnabled() const { return d->automaticGroupingEnabled; }

    std::optional<XMPP::Stanza::Error> Session::lastError() const { return d->lastError; }

    TieBreaker       *Session::tieBreaker() { return &tieBreaker_; }
    const TieBreaker *Session::tieBreaker() const { return &tieBreaker_; }

    Application *Session::newContent(const QString &ns, Origin senders)
    {
        if (d->state >= State::Finishing)
            return nullptr;
        auto pad = applicationPadFactory(ns);
        if (pad) {
            auto content = pad->manager()->startApplication(pad, pad->generateContentName(senders), d->role, senders);
            d->ownApplication(content);
            return content;
        }
        return nullptr;
    }

    Application *Session::content(const QString &contentName, Origin creator)
    {
        return d->contentList.value(ContentKey { contentName, creator });
    }

    void Session::addContent(Application *content)
    {
        Q_ASSERT(d->state < State::Finishing);
        d->withdrawnContentAdds.remove(ContentKey { content->contentName(), d->role });
        d->addAndInitContent(d->role, content);
        const ContentKey key { content->contentName(), content->creator() };
        // Preserve the existing independent-content path for applications
        // that do not opt into content-add recovery (e.g. file transfer).
        // Retryable shared-transport offers must instead wait and derive
        // their BUNDLE proposal from the next committed topology.
        if (d->state == State::Active && content->isLocal() && content->retriesContentAdd()
            && content->allowsSharedTransport() && d->groupingAllowed && d->automaticGroupingEnabled
            && !d->localGroupingsExplicit && !d->negotiatedGroups.isEmpty()
            && (d->waitingAck || d->incomingGroupExtension || d->outgoingGroupExtension)) {
            d->deferredContentAdds.insert(key, false);
            d->planStep();
            return;
        }
        d->deferredContentAdds.remove(key);
        if (d->state >= State::ApprovedToSend) {
            // Active content-add may extend an already-negotiated BUNDLE. Select
            // its concrete transport before prepare(), derive the full proposed
            // group from committed topology, and let the transport pad stage a
            // provisional membership on the existing physical association.
            if (d->state == State::Active && d->groupingAllowed && d->automaticGroupingEnabled
                && !d->localGroupingsExplicit && !d->outgoingGroupExtension && !d->incomingGroupExtension
                && content->creator() == d->role && content->allowsSharedTransport()) {
                if (!content->transport())
                    content->selectNextTransport();

                const auto newTransport = content->transport();
                if (newTransport && newTransport->pad() && newTransport->supportsSharedTransport()) {
                    const auto transportNs   = newTransport->pad()->ns();
                    int        selectedGroup = -1;
                    for (qsizetype index = 0; index < d->negotiatedGroups.size(); ++index) {
                        const auto &group = d->negotiatedGroups.at(index);
                        if (group.semantics != QLatin1String("BUNDLE") || group.contents.isEmpty()
                            || group.contents.contains(content->contentName()))
                            continue;

                        bool compatible = true;
                        for (const auto &name : group.contents) {
                            Application *member = nullptr;
                            for (auto it = d->contentList.cbegin(); it != d->contentList.cend(); ++it) {
                                if (it.key().first != name || it.value() == content
                                    || it.value()->state() >= State::Finishing)
                                    continue;
                                if (member) {
                                    compatible = false; // ambiguous content name
                                    break;
                                }
                                member = it.value();
                            }
                            if (!compatible || !member || !member->allowsSharedTransport()
                                || member->transportReplaceAwaitingAck() || member->transportReplaceInProgress()) {
                                compatible = false;
                                break;
                            }
                            const auto transport = member->transport();
                            if (!transport || !transport->pad() || !transport->supportsSharedTransport()
                                || transport->pad()->ns() != transportNs || !content->canShareTransport(transport)) {
                                compatible = false;
                                break;
                            }
                        }
                        if (!compatible)
                            continue;
                        if (selectedGroup >= 0) {
                            selectedGroup = -2; // more than one compatible established group: no automatic guess
                            break;
                        }
                        selectedGroup = int(index);
                    }

                    if (selectedGroup >= 0) {
                        auto proposal = d->negotiatedGroups;
                        proposal[selectedGroup].contents.append(content->contentName());
                        d->outgoingGroupExtension
                            = Private::PendingGroupExtension { ContentKey { content->contentName(), d->role },
                                                               d->negotiatedGroups, std::move(proposal),
                                                               ++d->nextGroupExtensionId, newTransport };
                    }
                }
            }

            // If we add content to an already initiated session then we are
            // going to send it immediately. Start application/transport prepare
            // only after the provisional grouping decision above.
            content->prepare();
        }
    }

    const QMap<ContentKey, Application *> &Session::contentList() const { return d->contentList; }

    void Session::setGrouping(const QString &groupType, const QStringList &group)
    {
        // Compatibility setter: replace all groups of these semantics. Use the
        // plural API to express multiple independently negotiated BUNDLE groups.
        auto groups = d->groups;
        groups.erase(std::remove_if(groups.begin(), groups.end(),
                                    [&groupType](const ContentGroup &g) { return g.semantics == groupType; }),
                     groups.end());
        if (!group.isEmpty())
            groups.append(ContentGroup { groupType, group });
        setGroupings(groups);
    }

    static bool validGroup(const ContentGroup &group)
    {
        if (group.semantics.trimmed().isEmpty())
            return false;
        QSet<QString> seen;
        for (const auto &name : group.contents) {
            if (name.isEmpty() || seen.contains(name))
                return false;
            seen.insert(name);
        }
        return true;
    }

    bool Session::setGroupings(const QList<ContentGroup> &groups)
    {
        if (d->state > State::ApprovedToSend && !Private::sameGroupings(groups, d->negotiatedGroups))
            return false;
        for (const auto &group : groups) {
            if (!validGroup(group))
                return false;
        }
        // One content cannot belong to two BUNDLE transports. For the initial
        // answer, check membership against the peer's offer as well.
        if (!validBundleAnswer(groups, groups)
            || (d->role == Origin::Responder && d->state <= State::ApprovedToSend
                && !validBundleAnswer(d->remoteGroups, groups)))
            return false;
        d->groups                   = groups;
        d->needNotifyGroup          = true;
        d->localGroupingsExplicit   = true;
        d->automaticGroupingsActive = false;
        return true;
    }

    QList<ContentGroup> Session::groupings() const { return d->groups; }
    QList<ContentGroup> Session::remoteGroupings() const { return d->remoteGroups; }
    QList<ContentGroup> Session::negotiatedGroupings() const { return d->negotiatedGroups; }

    std::optional<ContentGroup> Session::pendingGroupExtensionFor(const ContentKey &content) const
    {
        const Private::PendingGroupExtension *pending = nullptr;
        if (d->outgoingGroupExtension && d->outgoingGroupExtension->content == content)
            pending = &*d->outgoingGroupExtension;
        else if (d->incomingGroupExtension && d->incomingGroupExtension->content == content)
            pending = &*d->incomingGroupExtension;
        if (!pending)
            return std::nullopt;
        for (const auto &group : pending->offer) {
            if (group.semantics == QLatin1String("BUNDLE") && group.contents.contains(content.first))
                return group;
        }
        return std::nullopt;
    }

    void Session::refreshAutomaticGroupings(const QSet<Application *> &excluded)
    {
        if (!d->automaticGroupingEnabled || !d->groupingAllowed || d->localGroupingsExplicit
            || d->state > State::ApprovedToSend)
            return;

        struct EligibleContent {
            QString name;
            QString transportNamespace;
        };

        QHash<QString, int> nameCounts;
        for (auto app : std::as_const(d->contentList)) {
            if (app && app->state() < State::Finishing && !excluded.contains(app))
                ++nameCounts[app->contentName()];
        }

        QMap<QString, EligibleContent> eligibleByName;
        for (auto app : std::as_const(d->contentList)) {
            if (!app || app->state() >= State::Finishing || excluded.contains(app)
                || nameCounts.value(app->contentName()) != 1 || !app->allowsSharedTransport())
                continue;
            const auto transport = app->transport();
            if (!transport || !transport->pad() || !transport->supportsSharedTransport())
                continue;
            const auto transportNamespace = transport->pad()->ns();
            if (transportNamespace.isEmpty())
                continue;
            eligibleByName.insert(app->contentName(), EligibleContent { app->contentName(), transportNamespace });
        }

        QList<ContentGroup> automatic;
        if (d->role == Origin::Responder) {
            for (const auto &offer : std::as_const(d->remoteGroups)) {
                if (offer.semantics != QLatin1String("BUNDLE") || offer.contents.isEmpty())
                    continue;

                QMap<QString, QStringList> candidatesByTransport;
                QStringList                transportOrder;
                for (const auto &name : offer.contents) {
                    const auto it = eligibleByName.constFind(name);
                    if (it == eligibleByName.cend())
                        continue;
                    if (!candidatesByTransport.contains(it->transportNamespace))
                        transportOrder.append(it->transportNamespace);
                    candidatesByTransport[it->transportNamespace].append(name);
                }

                QStringList accepted;
                for (const auto &transportNamespace : std::as_const(transportOrder)) {
                    const auto candidate = candidatesByTransport.value(transportNamespace);
                    if (candidate.size() > accepted.size())
                        accepted = candidate;
                }
                if (!accepted.isEmpty())
                    automatic.append(ContentGroup { QStringLiteral("BUNDLE"), accepted });
            }
        } else {
            QMap<QString, QStringList> membersByTransport;
            for (auto it = eligibleByName.cbegin(); it != eligibleByName.cend(); ++it)
                membersByTransport[it->transportNamespace].append(it->name);
            for (auto it = membersByTransport.cbegin(); it != membersByTransport.cend(); ++it) {
                if (!it.value().isEmpty())
                    automatic.append(ContentGroup { QStringLiteral("BUNDLE"), it.value() });
            }
        }

        auto sameGroups = [](const QList<ContentGroup> &left, const QList<ContentGroup> &right) {
            if (left.size() != right.size())
                return false;
            for (qsizetype i = 0; i < left.size(); ++i) {
                if (left.at(i).semantics != right.at(i).semantics || left.at(i).contents != right.at(i).contents)
                    return false;
            }
            return true;
        };
        if (sameGroups(d->groups, automatic)) {
            d->automaticGroupingsActive = !automatic.isEmpty();
            return;
        }

        d->groups                   = automatic;
        d->automaticGroupingsActive = !automatic.isEmpty();
        d->needNotifyGroup          = true;
    }

    bool Session::validLocalGroupings() const
    {
        if (!validBundleAnswer(d->groups, d->groups)
            || (d->role == Origin::Responder && !validBundleAnswer(d->remoteGroups, d->groups)))
            return false;
        QHash<QString, int> names;
        for (auto app : d->contentList) {
            if (app->state() < State::Finishing)
                ++names[app->contentName()];
        }
        for (const auto &group : d->groups) {
            for (const auto &name : group.contents) {
                if (names.value(name) != 1)
                    return false;
            }
        }
        return true;
    }

    bool Session::validBundleAnswer(const QList<ContentGroup> &offer, const QList<ContentGroup> &answer)
    {
        // Initial group membership only (RFC 9143 sections 7.3 and 7.4).
        // Transport attributes, bundle-only and tagged-content selection require
        // application/transport negotiation and are not validated here.
        QHash<QString, int> offered;
        for (int index = 0; index < offer.size(); ++index) {
            const auto &group = offer[index];
            if (group.semantics != QLatin1String("BUNDLE"))
                continue;
            for (const auto &name : group.contents) {
                if (name.isEmpty() || offered.contains(name))
                    return false;
                offered.insert(name, index);
            }
        }
        QSet<int>     answeredGroups;
        QSet<QString> answeredMembers;
        for (const auto &group : answer) {
            if (group.semantics != QLatin1String("BUNDLE") || group.contents.isEmpty())
                continue;
            const int index = offered.value(group.contents.first(), -1);
            if (index < 0 || answeredGroups.contains(index))
                return false;
            answeredGroups.insert(index);
            for (const auto &name : group.contents) {
                if (offered.value(name, -1) != index || answeredMembers.contains(name))
                    return false;
                answeredMembers.insert(name);
            }
        }
        return true;
    }

    std::optional<QList<ContentGroup>> Session::parseGroupings(const QDomElement &jingleEl)
    {
        const auto ns = QStringLiteral("urn:xmpp:jingle:apps:grouping:0");
        // Group names map to SDP mids, not (creator, name) content keys. A
        // reference must identify exactly one top-level content in this offer
        // or answer. Do not resolve it against an older local session snapshot.
        QHash<QString, int> contentNames;
        for (auto el = jingleEl.firstChildElement(); !el.isNull(); el = el.nextSiblingElement()) {
            if (el.namespaceURI() == QLatin1String("urn:xmpp:jingle:1") && el.localName() == QLatin1String("content")) {
                const auto name = el.attribute(QStringLiteral("name"));
                if (!name.isEmpty())
                    ++contentNames[name];
            }
        }
        QList<ContentGroup> groups;
        for (auto el = jingleEl.firstChildElement(); !el.isNull(); el = el.nextSiblingElement()) {
            if (el.namespaceURI() != ns || el.localName() != QLatin1String("group"))
                continue;
            ContentGroup group { el.attribute(QStringLiteral("semantics")), {} };
            for (auto child = el.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
                if (child.namespaceURI() != ns || child.localName() != QLatin1String("content"))
                    continue;
                group.contents.append(child.attribute(QStringLiteral("name")));
            }
            if (!validGroup(group))
                return std::nullopt;
            // RFC 5888 section 6: ignore the whole group if any reference is
            // unresolved. Keeping just its known members would change its meaning.
            const bool resolved
                = std::all_of(group.contents.cbegin(), group.contents.cend(),
                              [&contentNames](const QString &name) { return contentNames.value(name) == 1; });
            if (!resolved)
                continue;
            groups.append(group);
        }
        return groups;
    }

    ApplicationManagerPad *Session::applicationPad(const QString &ns) { return d->applicationPads.value(ns); }

    TransportManagerPad *Session::transportPad(const QString &ns) { return d->transportPads.value(ns); }

    QPointer<Transport> Session::newOutgoingTransport(const QString &ns)
    {
        if (d->state >= State::Finishing)
            return {};
        auto pad = transportPadFactory(ns);
        if (pad) {
            return pad->manager()->newTransport(pad, d->role);
        }
        return QPointer<Transport>();
    }

    QString Session::preferredApplication() const
    {
        // TODO some heuristics to detect preferred application
        if (d->applicationPads.size()) {
            return d->applicationPads.constBegin().key();
        }
        return QString();
    }

    QStringList Session::allApplicationTypes() const { return d->applicationPads.keys(); }

    void Session::setLocalJid(const Jid &jid) { d->localParty = jid; }

    void Session::accept()
    {
        Q_ASSERT(d->role == Origin::Responder && d->state == State::Created);
        // Incoming initial signaling is filtered before the application selects
        // its method. Do not accept a previously authenticated offer from
        // another method, or an unavailable required method.
        if (!d->encryptionMethodId.isEmpty()
            && ((isEndToEndRequired() && !d->encryptionSession)
                || (d->peerAuthentication.isValid() && d->peerAuthentication.method != d->encryptionMethodId))) {
            terminate(Reason::SecurityError,
                      QStringLiteral("Selected Jingle encryption method unavailable or mismatched"));
            return;
        }
        // So we presented a user incoming session in UI, the user modified it somehow and finally accepted.
        d->state = State::ApprovedToSend;
        d->notifyPads<&SessionManagerPad::onLocalAccepted>();

        // Grouping must be decided before the first concrete transport starts
        // preparing. Some applications (notably file transfer over SCTP) prepare
        // their transport synchronously, while RTP first waits for its media
        // backend. Preselect every local transport up front so a mixed BUNDLE
        // never allocates an independent association merely due to callback order.
        if (d->groupingAllowed
            && ((d->automaticGroupingEnabled && !d->localGroupingsExplicit) || !d->groups.isEmpty())) {
            const auto contents = d->contentList.values();
            for (auto content : contents) {
                if (content && content->creator() == d->role && !content->transport()
                    && content->state() < State::Finishing)
                    content->selectNextTransport();
            }
            refreshAutomaticGroupings();
        }

        for (auto &c : d->contentList)
            c->prepare();
        d->planStep();
    }

    void Session::initiate()
    {
        if (d->role != Origin::Initiator || d->state != State::Created || d->initiationRequested)
            return;
        d->initiationRequested = true;
        d->manager->prepareOutgoing(this);
    }

    void Session::initiateAfterDiscovery()
    {
        if (isEndToEndRequired() && !d->encryptionMethodId.isEmpty() && !d->encryptionSession) {
            d->terminateReason
                = Reason(Reason::SecurityError, QStringLiteral("Selected Jingle encryption method unavailable"));
            d->setSessionFinished();
            return;
        }
        d->groupingAllowed = checkPeerCaps(QLatin1String("urn:ietf:rfc:5888"));
        QPointer<Session> guard(this);
        emit initiated();
        if (guard && d->state == State::Created) {
            d->state = State::ApprovedToSend;
            d->notifyPads<&SessionManagerPad::onLocalAccepted>();

            for (auto &c : d->contentList)
                c->markInitialApplication(true);

            if (d->groupingAllowed
                && ((d->automaticGroupingEnabled && !d->localGroupingsExplicit) || !d->groups.isEmpty())) {
                const auto contents = d->contentList.values();
                for (auto content : contents) {
                    if (content && content->creator() == d->role && !content->transport()
                        && content->state() < State::Finishing)
                        content->selectNextTransport();
                }
                refreshAutomaticGroupings();
            }

            for (auto &c : d->contentList)
                c->prepare();
            d->planStep();
        }
    }

    QString Session::reserveSid(const QString &requestedSid)
    {
        if (d->role != Origin::Initiator || d->state != State::Created)
            return {};
        if (d->sid.isEmpty())
            d->sid = d->manager->registerSession(this, requestedSid);
        else if (!requestedSid.isEmpty() && d->sid != requestedSid)
            return {};
        return d->sid;
    }

    void Session::terminate(Reason::Condition cond, const QString &comment)
    {
        if (d->state == State::Finished)
            return;
        if (d->role == Origin::Initiator && d->state == State::Created && d->initiationRequested) {
            d->terminateReason = Reason(cond, comment);
            d->setSessionFinished();
            return;
        }
        if (d->role == Origin::Initiator && d->state == State::ApprovedToSend) {
            d->setSessionFinished();
            return;
        }
        d->state           = State::Finishing;
        d->terminateReason = Reason(cond, comment);
        d->planStep();
    }

    TransportManagerPad *Session::transportPadFactory(const QString &ns)
    {
        auto pad = d->transportPads.value(ns);
        if (!pad) {
            pad = d->manager->transportPad(this, ns);
            if (pad) {
                pad->setParent(this);
                d->transportPads.insert(ns, pad);
                connect(pad, &QObject::destroyed, this, [this, ns]() { d->transportPads.remove(ns); });
            }
        }
        return pad;
    }

    ApplicationManagerPad *Session::applicationPadFactory(const QString &ns)
    {
        auto pad = d->applicationPads.value(ns);
        if (!pad) {
            pad = d->manager->applicationPad(this, ns);
            if (pad) {
                pad->setParent(this);
                d->applicationPads.insert(ns, pad);
                connect(pad, &QObject::destroyed, this, [this, ns]() { d->applicationPads.remove(ns); });
            }
        }
        return pad;
    }

    bool Session::incomingInitiate(const Jingle &jingle, const QDomElement &jingleEl)
    {
        auto peerGroups = parseGroupings(jingleEl);
        if (!peerGroups) {
            d->lastError = Stanza::Error(Stanza::Error::ErrorType::Cancel, Stanza::Error::ErrorCond::BadRequest);
            return false;
        }
        d->sid      = jingle.sid();
        d->origFrom = d->otherParty;
        if (!d->mucPeer && jingle.initiator().isValid() && !jingle.initiator().compare(d->origFrom)) {
            d->otherParty = jingle.initiator();
        }

        Private::AddContentError err;
        Reason::Condition        cond;
        QList<Application *>     apps;
        QList<QDomElement>       rejects;

        QPointer<Session> session(this);
        std::tie(err, cond, apps, rejects) = d->parseContentAddList(jingleEl);
        if (!session)
            return false;
        switch (err) {
        case Private::AddContentError::Unparsed:
        case Private::AddContentError::Unexpected:
            return false;
        case Private::AddContentError::Unsupported:
            d->terminateReason = Reason(cond);
            d->planStep();
            return true;
        case Private::AddContentError::Ok:
            Q_ASSERT(!apps.isEmpty());
            d->remoteGroups                     = *peerGroups;
            d->initialIncomingUnacceptedContent = apps;
            for (auto app : std::as_const(apps)) {
                app->markInitialApplication(true);
                d->addAndInitContent(Origin::Initiator, app);
            }
            refreshAutomaticGroupings();
            d->planStep();
            return true;
        }
        Q_ASSERT(false);
        return false; // unreachable
    }

    bool Session::updateFromXml(Action action, const QDomElement &jingleEl, std::function<void()> *afterReply)
    {
        QStringList names;
        for (auto content = jingleEl.firstChildElement(QStringLiteral("content")); !content.isNull();
             content      = content.nextSiblingElement(QStringLiteral("content")))
            names.append(content.attribute(QStringLiteral("name")));
        qInfo("jingle sid=%s receive action=%s contents=%s state=%d", qUtf8Printable(d->sid),
              qUtf8Printable(jingleEl.attribute(QStringLiteral("action"), QString::number(int(action)))),
              qUtf8Printable(names.join(QLatin1Char(','))), int(d->state));
        if (d->state == State::Finished) {
            d->lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                               XMPP::Stanza::Error::ErrorCond::UnexpectedRequest);
            ErrorUtil::fill(jingleEl.ownerDocument(), *d->lastError, ErrorUtil::OutOfOrder);
            return false;
        }

        noteIncomingActivity();
        switch (action) {
        case Action::ContentAccept:
            return d->handleIncomingContentAccept(jingleEl);
        case Action::ContentAdd:
            return d->handleIncomingContentAdd(jingleEl);
        case Action::ContentModify:
            return d->handleIncomingContentModify(jingleEl);
        case Action::ContentReject:
            return d->handleIncomingContentRemove(jingleEl, true);
        case Action::ContentRemove:
            return d->handleIncomingContentRemove(jingleEl);
        case Action::DescriptionInfo:
            return d->handleIncomingDescriptionInfo(jingleEl);
        case Action::SecurityInfo:
            break;
        case Action::SessionAccept:
            return d->handleIncomingSessionAccept(jingleEl);
        case Action::SessionInfo:
            return d->handleIncomingSessionInfo(jingleEl);
        case Action::SessionInitiate: // impossible case. but let compiler be happy
            break;
        case Action::SessionTerminate:
            return d->handleIncomingSessionTerminate(jingleEl);
        case Action::TransportAccept:
            return d->handleIncomingTransportAccept(jingleEl);
        case Action::TransportInfo:
            return d->handleIncomingTransportInfo(jingleEl);
        case Action::TransportReject:
            return d->handleIncomingTransportReject(jingleEl);
        case Action::TransportReplace:
            return d->handleIncomingTransportReplace(jingleEl, afterReply);
        case Action::NoAction:
            break;
        }

        d->lastError = XMPP::Stanza::Error(XMPP::Stanza::Error::ErrorType::Cancel,
                                           XMPP::Stanza::Error::ErrorCond::FeatureNotImplemented);
        return false;
    }
}}

#include "jingle-session.moc"
