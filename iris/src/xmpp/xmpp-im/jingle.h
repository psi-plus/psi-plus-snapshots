/*
 * jignle.h - General purpose Jingle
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

#ifndef JINGLE_H
#define JINGLE_H

#include <iris/iris_export.h>

#include <iris/xmpp-core/xmpp_stanza.h>
#include <iris/xmpp-im/jingle-pub.h>
#include <iris/xmpp-im/xmpp_jinglemessage.h>

#include <QObject>
#include <QSharedDataPointer>
#include <QSharedPointer>
#include <optional>

#include <functional>

class QDomDocument;
class QDomElement;

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
Q_MOC_INCLUDE(<iris / xmpp - im / xmpp_message.h>)
#endif

namespace XMPP {
class Client;
class Message;
class Task;

namespace Jingle {
    extern IRIS_EXPORT const QString NS;

    class Manager;
    class Session;
    class SignalingFilter;
    class TieBreaker;
    namespace JET {
        class Manager;
    }
    class OmemoDtlsVerification;
    namespace RTP {
        class Manager;
    }

    // Local protection policy, independent of method and negotiated state.
    enum class EncryptionPolicy { Disabled, Preferred, Required };

    enum class Origin { None, Both, Initiator, Responder };

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    inline uint qHash(const XMPP::Jingle::Origin &o, uint seed = 0) { return ::qHash(int(o), seed); }
#else
    inline size_t qHash(const XMPP::Jingle::Origin &o, size_t seed = 0) { return ::qHash(int(o), seed); }
#endif

    /*
     Session states:
      * Created           - new session
      * ApprovedToSend    - user accepted session but it's not yet ready for session-initiate/accept message
      * Unacked           - session-initiate/accept was sent. wait for IQ ack
      * Pending           - local only: session-initiate was acknowledged. awaits session-accept.
      * Active            - session was accepted and now active.
      * Finihed           - session-terminate was sent/received

     Local app states:
      * Created           - after constructor till local user initiates the sending
      * ApprovedToSend    - user already clicked "send" but our offer is not ready yet (collecting candidates)
      * Unacked           - initial offer is sent but no iq result yet
      * Pending           - got iq result but no accept (answer) request yet
      * Accepted          - remote accepted the app. waiting for start() (for example when all session is accepted)
      * Connecting        - session was accepted (or content-accepted for early-session). negotiating connection
      * Active            - connection was established. now real data passes.
      * Finishing         - need to send some final statuses over signalling
      * Finished          - app was removed from session

     Remote app states:
      * Created           - after constructor till local user accepts the app
      * ApprovedToSend    - user already accepted but our answer is not ready yet (collecting candidates)
      * Unacked           - the answer is sent but no iq result yet
      * Accepted          - waiting for start() (for example when all session is accepted)
      * Connecting        - session was accepted (or content-accepted for early-session). negotiating connection
      * Active            - connection was established. now real data passes.
      * Finishing         - need to send some final statuses over signalling
      * Finished          - app was removed from session

     Local transport states (our initial offer or our outgoing transport-replace):
      * Created           - initial: just after constructor but before "send" button was pushed.
      *                     replace: if previous was > Created then replace will start right from ApprovedToSend
      * ApprovedToSend    - initial: we are preparing initial offer ("send" was pushed already)
      *                     replace: we are going to replace previously sent trasport offer. preparing new one
      * Unacked           - no iq "result" yet
      * Pending           - got iq result but no any kind of transport accept
      * Accepted          - session/content/transport-replace accepted. app should start negotiation explicitly
      * Connecting        - connetion negotiation
      * Active            - traferring data
      * Finished          - In failure case: Needs to report transport failure / replace / reject

     Remote transport states (remote initial offer or remote transport-replace):
      * Created           - short-term state before the initial offer has been parsed
      * Pending           - initial: local user hasn't accepted yet the offer
      *                     replace: remote changes its own offer before local accepted anything
      * ApprovedToSend    - initial/replace: user accepted the offer. we are preparing our response
      * Unacked           - no iq "result" yet
      * Accepted          - session/content/transport-replace accepted. app should start negotiation explicitly
      * Connecting        - connetion negotiation
      * Active            - traferring data
      * Finished          - In failure case: Needs to report transport failure / replace / reject

     Locally initiated session passes all the above and remotely initiated skips Pending.
    */
    enum class State { Created, ApprovedToSend, Unacked, Pending, Accepted, Connecting, Active, Finishing, Finished };

    enum class Action { // ordered by priority. first sent first
        NoAction,       // non-standard, just a default
        TransportAccept,
        TransportInfo,
        TransportReject,
        TransportReplace,
        SessionInfo,
        ContentAccept,
        ContentAdd,
        ContentModify,
        ContentReject,
        ContentRemove,
        DescriptionInfo,
        SecurityInfo,
        SessionAccept,
        SessionInitiate,
        SessionTerminate
    };

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    inline uint qHash(const XMPP::Jingle::Action &o, uint seed = 0) { return ::qHash(int(o), seed); }
#else
    inline size_t qHash(const XMPP::Jingle::Action &o, size_t seed = 0) { return ::qHash(int(o), seed); }
#endif

    /*
    Categorization by speed, reliability and connectivity
    - speed: realtim, fast, slow
    - reliability: reliable, not reliable (some transport can both modes)
    - connectivity: always connect, hard to connect

    Some transports may change their qualities, so we have to consider worst case.

    ICE-UDP: RealTime, Not Reliable, Hard To Connect
    S5B:     Fast,     Reliable,     Hard To Connect
    IBB:     Slow,     Reliable,     Always Connect

    Also most of transports may add extra features but it's matter of configuration.
    For example all of them can enable p2p crypto mode (<security/> should work here)
    */
    enum class TransportFeature {
        HighProbableConnect = 0x01, // e.g ICE. ICE will have priority over others thanks to Fast|MessageOriented
        AlwaysConnect       = 0x02, // e.g. IBB. basically it's always connected

        // 0x04 is reserved for possible Unordered
        Ordered = 0x08, // where MessageOriented transport guarantees ordered delivery

        // exclusive
        Unreliable = 0x10, // losses are acceptable
        Reliable   = 0x20, // losses are unacceptable

        Fast        = 0x40, // assumes p2p or some light proxies like TURN/S5B (likely everything but IBB)
        LowOverhead = 0x80, // p2p only

        // exclusive
        StreamOriented  = 0x200,
        MessageOriented = 0x400,

        // exclusive
        DataOriented = 0x800, // the goal is to deliver data
        LiveOriented = 0x1000 // the goal is keep data synchronized with time (e.g. for rtp)
    };
    Q_DECLARE_FLAGS(TransportFeatures, TransportFeature)
    Q_DECLARE_OPERATORS_FOR_FLAGS(TransportFeatures)

    // Several logical transports may share a signaling namespace. Each
    // profile describes a single connection and its additional disco features.
    struct TransportProfile {
        QString           ns;
        TransportFeatures features;
        QStringList       requiredCaps;

        bool matches(TransportFeatures requested) const { return (features & requested) == requested; }
    };

    using ContentKey       = QPair<QString, Origin>;
    using OutgoingUpdateCB = std::function<void(Task *)>;

    // list of elements to b inserted to <jingle> and success callback
    using OutgoingUpdate = std::tuple<QList<QDomElement>, OutgoingUpdateCB>;

    // transport element and success callback
    using OutgoingTransportInfoUpdate = std::tuple<QDomElement, OutgoingUpdateCB>;

    class ErrorUtil {
    public:
        enum {
            UnknownError, // unparsed/unknown error
            OutOfOrder,
            TieBreak,
            UnknownSession,
            UnsupportedInfo,
            Last
        };

        static const char *names[Last];

        static XMPP::Stanza::Error make(QDomDocument &doc, int jingleCond,
                                        XMPP::Stanza::Error::ErrorType type = XMPP::Stanza::Error::ErrorType::Cancel,
                                        XMPP::Stanza::Error::ErrorCond condition
                                        = XMPP::Stanza::Error::ErrorCond::UndefinedCondition,
                                        const QString &text = QString());

        static XMPP::Stanza::Error makeTieBreak(QDomDocument &doc);
        static XMPP::Stanza::Error makeOutOfOrder(QDomDocument &doc);

        static void fill(QDomDocument doc, XMPP::Stanza::Error &error, int jingleCond);
        static int  jingleCondition(const XMPP::Stanza::Error &error);
    };

    class Jingle {
    public:
        Jingle();                                  // make invalid jingle element
        Jingle(Action action, const QString &sid); // start making outgoing jingle
        Jingle(const QDomElement &e);              // likely incoming
        Jingle(const Jingle &);
        ~Jingle();

        QDomElement    toXml(QDomDocument *doc) const;
        inline bool    isValid() const { return d != nullptr; }
        Action         action() const;
        const QString &sid() const;
        const Jid     &initiator() const;
        void           setInitiator(const Jid &jid);
        const Jid     &responder() const;
        void           setResponder(const Jid &jid);

    private:
        class Private;
        QSharedDataPointer<Private> d;
        Jingle::Private            *ensureD();
    };

    class Reason {
        class Private;

    public:
        enum Condition {
            NoReason = 0, // non-standard, just a default
            AlternativeSession,
            Busy,
            Cancel,
            ConnectivityError,
            Decline,
            Expired,
            FailedApplication,
            FailedTransport,
            GeneralError,
            Gone,
            IncompatibleParameters,
            MediaError,
            SecurityError,
            Success,
            Timeout,
            UnsupportedApplications,
            UnsupportedTransports
        };

        Reason();
        ~Reason();
        Reason(Condition cond, const QString &text = QString());
        Reason(const QDomElement &el);
        Reason(const Reason &other);
        Reason     &operator=(const Reason &);
        inline bool isValid() const { return d != nullptr; }
        Condition   condition() const;
        void        setCondition(Condition cond);
        QString     text() const;
        void        setText(const QString &text);

        QDomElement toXml(QDomDocument *doc) const;

    private:
        Private *ensureD();

        QSharedDataPointer<Private> d;
    };

    class ContentBase {
    public:
        inline ContentBase() { }
        ContentBase(Origin creator, const QString &name);
        ContentBase(const QDomElement &el);

        inline bool isValid() const
        {
            return (creator == Origin::Initiator || creator == Origin::Responder) && !name.isEmpty() && validSenders;
        }

        inline QDomElement toXml(QDomDocument *doc, const char *tagName, const QString &ns = QString()) const
        {
            return toXml(doc, QLatin1String(tagName), ns);
        }
        QDomElement   toXml(QDomDocument *doc, const QString &tagName, const QString &ns = QString()) const;
        static Origin creatorAttr(const QDomElement &el);
        static bool   setCreatorAttr(QDomElement &el, Origin creator);

        Origin  creator = Origin::None;
        QString name;
        Origin  senders = Origin::Both;
        QString disposition; // default "session"
    private:
        bool validSenders = true;
    };

    class Security { };

    /**
     * @brief The SessionManagerPad class - TransportManager/AppManager PAD
     *
     * The class is intended to be used to monitor global session events
     * as well as send them in context of specific application type.
     *
     * For example a session has 3 content elements (voice, video and whiteboard).
     * voice and video are related to RTP application while whiteaboard (Jingle SXE)
     * is a different application. Therefore the session will have 2 pads:
     * rtp pad and whitebaord pad.
     * The pads are connected to both session and transport/application manager
     * and their main task to handle Jingle session-info events.
     *
     * SessionManagerPad is a base class for all kinds of pads.
     * UI can connect to its signals.
     */
    class SessionManagerPad : public QObject {
        Q_OBJECT
    public:
        explicit SessionManagerPad(Session *session = nullptr);
        ~SessionManagerPad() override;
        virtual QDomElement takeOutgoingSessionInfoUpdate();
        virtual QString     ns() const      = 0;
        virtual Session    *session() const = 0;
        TieBreaker         *tieBreaker() const;

        virtual void onLocalAccepted(); // changing to prepare state
        virtual void onSend();          // local stuff is prepared we are going to send it to remote

        virtual void  populateOutgoing(Action action, QDomElement &el);
        QDomDocument *doc() const;

    protected:
        void destroyOwnedObjects();

    private:
        friend class Session;
    };

    class ApplicationManager;
    class ApplicationManagerPad;
    class TransportManager;
    class TransportManagerPad;
    class IRIS_EXPORT Manager : public QObject {
        Q_OBJECT

    public:
        explicit Manager(XMPP::Client *client = nullptr);
        ~Manager();

        XMPP::Client *client() const;

        void       setRedirection(const Jid &to);
        const Jid &redirectionJid() const;

        // Application implementations may live outside Iris, but all signaling
        // remains owned and dispatched by this single Jingle manager.
        void                   registerApplication(ApplicationManager *app);
        void                   unregisterApp(const QString &ns);
        bool                   isRegisteredApplication(const QString &ns);
        ApplicationManagerPad *applicationPad(Session       *session,
                                              const QString &ns); // allocates new pad on application manager

        void                 registerTransport(TransportManager *transport);
        void                 unregisterTransport(const QString &ns);
        bool                 isRegisteredTransport(const QString &ns);
        TransportManagerPad *transportPad(Session       *session,
                                          const QString &ns); // allocates new pad on transport manager
        QList<TransportProfile> availableTransportProfiles(TransportFeatures features) const;
        QStringList             availableTransports(const TransportFeatures &features = TransportFeatures()) const;

        QStringList discoFeatures() const;

        /**
         * @brief isAllowedParty checks if the remote jid allowed to initiate a session
         * @param jid - remote jid
         * @return true if allowed
         */
        bool isAllowedParty(const Jid &jid) const;
        void setRemoteJidChecker(std::function<bool(const Jid &)> checker);

        Session *session(const Jid &remoteJid, const QString &sid);
        Session *newSession(const Jid &j);
        Session *newSession(const Jid &j, const QString &sid);
        QString  registerSession(Session *session, const QString &requestedSid = QString());
        const std::optional<XMPP::Stanza::Error> &lastError() const;

        PublicationManager    *publicationManager() const;
        RTP::Manager          *rtpManager() const;
        JET::Manager          *jet() const;              // nullptr when no JET provider is registered
        OmemoDtlsVerification *dtlsVerification() const; // optional DTLS fingerprint handler

        bool messageInitiationEnabled() const;
        void setMessageInitiationEnabled(bool enabled);
        bool sendMessageInitiation(const Jid &to, const MessageInitiation &initiation);

        /// Filters are not owned; remove them before they are destroyed.
        void addSignalingFilter(SignalingFilter *filter);
        void removeSignalingFilter(SignalingFilter *filter);
        /// Internal: sends a Jingle IQ through the filters; @a send gets the IQ to send or an error.
        void sendFiltered(const Jid &to, const QDomElement &iq,
                          std::function<void(const QDomElement &, const std::optional<XMPP::Stanza::Error> &)> send);

        // Source-compatible shortcuts for the original local-only XEP-0358 API.
        // Durable/PubSub publications should use publicationManager() directly.
        using PublishedSessionFactory = XMPP::Jingle::PublishedSessionFactory;
        JinglePub                registerPublishedSession(JinglePub publication, PublishedSessionFactory factory);
        void                     unregisterPublishedSession(const QString &id);
        JinglePub                publishedSession(const QString &id) const;
        PublishedSessionRequest *requestPublishedSession(const Jid &publisher, const QString &id,
                                                         QObject *parent = nullptr);

        void detachSession(Session *s); // disconnect the session from manager
    signals:
        void discoFeaturesChanged();
        void incomingSession(Session *);
        void incomingMessageInitiation(const XMPP::Message &message, const XMPP::Jingle::MessageInitiation &initiation);

    private:
        friend class JTPush;
        friend class Session;
        void prepareOutgoing(Session *session);
        friend class OmemoDtlsVerification;
        friend class XMPP::Client;
        friend class XMPP::Message;

        std::optional<std::any> parseMessageInitiationDescription(const QDomElement &element) const;
        QDomElement serializeMessageInitiationDescription(const QString &applicationNamespace, const std::any &data,
                                                          QDomDocument *document) const;
        void        shutdown();
        void        clientPresenceAvailable();
        void        registerDtlsVerification(OmemoDtlsVerification *verifier);
        Session    *incomingSessionInitiate(const Jid &from, const Jingle &jingle, const QDomElement &jingleEl);
        void        receiveFiltered(const QDomElement &iq);

        class Private;
        std::unique_ptr<Private> d;
    };

    Origin negateOrigin(Origin o);

    /**
     * Asynchronous rewriting of Jingle signaling, e.g. to protect DTLS fingerprints end to end
     * (docs/jingle-e2e.md). Filters run in registration order on every <jingle/> of an IQ set. While
     * a filter works on an IQ of a session, later IQs of that session in the same direction wait,
     * so the order on the wire and in processing is kept. Without filters nothing is delayed.
     */
    class IRIS_EXPORT SignalingFilter {
    public:
        /// Completion of a filter: the rewritten <jingle/> (a null element keeps the input), or an
        /// error. An incoming IQ is then answered with the error; an outgoing one fails with it.
        using Done = std::function<void(const QDomElement &jingle, const std::optional<XMPP::Stanza::Error> &error)>;

        virtual ~SignalingFilter();
        /// Return true to take @a jingle from @a from and call @a done exactly once, maybe later.
        virtual bool filterIncoming(const Jid &from, const QDomElement &jingle, const Done &done);
        /// The same for a <jingle/> going to @a to.
        virtual bool filterOutgoing(const Jid &to, const QDomElement &jingle, const Done &done);
        /// Add extensions to an outgoing XEP-0353 message.
        virtual void decorateMessageInitiation(const Jid &to, MessageInitiation &initiation);
        /// Service discovery features the filter adds to Manager::discoFeatures().
        virtual QStringList discoFeatures() const;
    };

} // namespace Jingle
} // namespace XMPP

#endif // JINGLE_H
