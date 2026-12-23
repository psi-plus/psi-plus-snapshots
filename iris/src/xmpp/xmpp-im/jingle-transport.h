/*
 * jignle-transport.h - Base Jingle transport classes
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

#ifndef JINGLE_TRANSPORT_H
#define JINGLE_TRANSPORT_H

#include <iris/xmpp-im/jingle-connection.h>
#include <iris/xmpp-im/jingle.h>

#include <QPointer>
#include <QSet>
#include <QVariant>

#include <memory>
#include <optional>

namespace XMPP { namespace Jingle {

    class TransportManager;
    class Application;
    class TransportManagerPad : public SessionManagerPad {
        Q_OBJECT
    public:
        using SessionManagerPad::SessionManagerPad;

        virtual TransportManager *manager() const = 0;
        QString requestedNamespace() const { return property("_iris_jingle_transport_namespace").toString(); }

        // Report received peer traffic, never local writes or queued outgoing data.
        void noteIncomingActivity() const;

    protected:
        // Transport implementations can inspect their provisional group without
        // exposing signaling transactions through Session's public API.
        QStringList pendingGroupMembersFor(const ContentKey &) const;

    private:
        friend class Session;
        // Internal dynamic grouping transaction hooks. A transport pad that stages
        // provisional shared membership may commit/rollback it when the
        // corresponding content-add/content-accept negotiation completes.
        virtual bool commitGroupExtension(const ContentKey &) { return false; }
        virtual void rollbackGroupExtension(const ContentKey &) { }
    };

    class Transport : public QObject {
        Q_OBJECT
    public:
        Transport(TransportManagerPad *pad, Origin creator);
        ~Transport() override;

        /*enum Direction { // incoming or outgoing file/data transfer.
            Outgoing,
            Incoming
        };*/

        inline Origin creator() const { return _creator; }
        inline State  state() const { return _state; }
        inline State  prevState() const { return _prevState; }
        enum class FailureDisposition { TryNextTransport, AbortContent };
        FailureDisposition          failureDisposition() const { return failureDisposition_; }
        inline Reason               lastReason() const { return _lastReason; }
        inline XMPP::Stanza::Error  lastError() const { return _lastError; }
        inline TransportManagerPad *pad() const { return _pad; }
        bool                        isRemote() const;
        inline bool                 isLocal() const { return !isRemote(); }

        /**
         * @brief Start preparing the transport signaling offer or answer.
         *
         * Implementations should collect the information needed for their `<transport/>` element and emit updated()
         * when signaling can proceed. Candidate-based transports may emit updated() more than once as more candidates
         * become available.
         */
        virtual void prepare() = 0;

        /**
         * @brief Start connectivity negotiation after the transport has been accepted by signaling.
         *
         * For a local transport this may start candidate connectivity checks; for a remote transport it may start
         * connecting to the peer's candidates. In-band transports may become usable immediately.
         */
        virtual void start() = 0;
        virtual void stop();

        /**
         * @brief Stop and schedule deletion unless an application uses this transport.
         *
         * The transport pad owns every transport of its session. Code that creates a candidate transport but does not
         * install it with Application::setTransport() releases it with this call instead of waiting for session end.
         */
        void releaseIfUnused();

        /**
         * An owned, transport-specific incoming update produced without mutating
         * the live transport. Session code can prepare every member of a batch
         * before committing any of them.
         */
        class PreparedUpdate {
        public:
            virtual ~PreparedUpdate() = default;
        };
        using PreparedUpdatePtr = std::unique_ptr<PreparedUpdate>;

        enum class PrepareUpdateStatus {
            Ready,       // owned payload is fully parsed and can be committed
            Invalid,     // payload is malformed or invalid for the current transport state
            Unsupported, // provider has no side-effect-free staging implementation
        };
        struct PrepareUpdateResult {
            PrepareUpdateStatus                status = PrepareUpdateStatus::Unsupported;
            PreparedUpdatePtr                  update;
            std::optional<XMPP::Stanza::Error> error;

            explicit operator bool() const { return status == PrepareUpdateStatus::Ready && bool(update); }
        };

        /**
         * Parse and validate an incoming <transport/> payload into an owned value.
         *
         * Implementations must not mutate transport/network state, emit signals,
         * schedule work or invoke application callbacks from this method. The
         * default is fail-closed (Unsupported) for transports not yet migrated.
         */
        virtual PrepareUpdateResult prepareUpdate(const QDomElement &el);

        /**
         * Apply a value previously returned by prepareUpdate().
         *
         * The caller owns transport/Application identity checks around this
         * reentrant boundary. Implementations must reject values of another
         * transport type without side effects.
         */
        virtual bool commitPreparedUpdate(PreparedUpdatePtr update);

        // Compatibility entry point for callers that do not batch updates.
        // Built-in transports implement it through prepareUpdate()/commitPreparedUpdate().
        virtual bool update(const QDomElement &el) = 0;
        virtual bool hasUpdates() const            = 0;

        /**
         * @brief Get an session update from the transport which looks most appropriate
         * @param ensureTransportElement - return minimal transport element even if no updates.
         *                                 The parameters is mostly required to satisfy XEP-0166 requirement
         *                                 for <transport/> element in the <content/> element
         * @return dom element and optional task completion callback
         */
        virtual OutgoingTransportInfoUpdate takeOutgoingUpdate(bool ensureTransportElement = false) = 0;
        virtual bool                        isValid() const                                         = 0;

        // returns all the available transport features while addChannel() can use just a subset of them
        virtual TransportFeatures features() const = 0;

        // Transport capability: true when this transport can multiplex multiple
        // Jingle contents over one physical association. Grouping requires both
        // this capability and Application::allowsSharedTransport().
        virtual bool supportsSharedTransport() const { return false; }

        // Native peer-authenticated encryption for the selected transport.
        // A positive capability is a negotiation option, not proof of an
        // authenticated connection. Once required, the transport must fail
        // closed before making a data channel usable.
        virtual bool supportsAuthenticatedEncryption() const { return false; }
        virtual bool requireAuthenticatedEncryption() { return false; }
        // Actual authentication of the established association, not peer caps.
        virtual bool hasAuthenticatedEncryption() const { return false; }

        // The application configures native protection on this logical
        // transport once, before preparation. It is not a session-wide setting.
        virtual bool     setEncryptionPolicy(EncryptionPolicy policy);
        EncryptionPolicy encryptionPolicy() const { return encryptionPolicy_.value_or(EncryptionPolicy::Disabled); }

        // a component is basically is a subconnection usually with a dedicated IP port. A component may have one or
        // more channels. Components are pretty much generic but channels aren't. Channels give connection objects,
        // while components are rather indexes.

        /**
         * @brief maxSupportedComponents
         * @return max number of components >=1.
         *
         * If the function returns -1 then it assumes number of components is unlimited. Even so it may depend on some
         * factors like number of still available udp ports for example for udp based transport.
         */
        virtual int maxSupportedComponents() const;

        /**
         * @brief setComponentsCount set desired amount of components
         *
         * Note, by default there there is 1 component. So if 1 is enough for an application this function can be
         * ignored. The function is not allowed to be called after negotiation has been started. In other words call
         * it before `prepare()` call.
         */
        virtual void setComponentsCount(int count);

        /**
         * @brief maxSupportedChannelsPerComponent returns max number supported channels for specific features set
         * @param features - required features
         * @return number of channel. 0 if not supported for given features set or non-zero if suported.
         *
         * Transports MUST reimplement this method, otherwise by default it's 0 (the transport won't work)
         *
         * Channels transfer some specific data. For example if those are DataOriented channels then for ICE transport
         * we can assume max SCTP channels. Again for ICE and time-oriented channels it's 1 since the transport doesn't
         * handle any channel protocols in this case and it's up to the application to do any multiplexing.
         */
        virtual int maxSupportedChannelsPerComponent(TransportFeatures features) const;

        /**
         * @brief addChannel adds a channel to the component.
         * @param features   - required channel features. like DataOriented for example
         * @param id         - channel id. can be used for demultiplexed incoming negotiations
         * @param component  - index of component to add the channel to. If -1 then into the most appropriate.
         * @return connection object which eventually will fire `connected()` signal
         *
         * It's necessary to add components in advance since we always have at least one component.
         * For example a file transfer transport may just call `addChannel(TransportFeature::DataOriented)` to have
         * reliable connection object on the component 0. Transports not supporting components notation are considered
         * to support just one component with index 0
         */
        virtual Connection::Ptr addChannel(TransportFeatures features, const QString &id, int componentIndex = -1) = 0;

        /**
         * @brief channels
         * @return the list of all added channels both local and remote
         */
        virtual QList<Connection::Ptr> channels() const = 0;

        /**
         * @brief addAcceptor adds a connection acceptor for incoming connections
         * @param features minimal required set of features of the connection
         * @param acceptor a callback function which returns true is connection was accepted
         * @param componentIndex index of component to catch connections on or -1 to catch on all components
         *
         * It's up to the application what to do with connecteion passed to the callback. If the callback returns true
         * it mean application accepted the conenction and likely attached some signals to it and prepared for any use.
         */
        void addAcceptor(TransportFeatures features, ConnectionAcceptorCallback &&acceptor, int componentIndex = -1);

        /**
         * @brief acceptors returns all registered connection acceptors
         * @return list of acceptors
         */
        const QList<ConnectionAcceptor> &acceptors() const;

    signals:
        /**
         * Found signaling updates that have to be sent. The session will eventually call takeOutgoingUpdate(). If a
         * transport is immediately ready it still has to emit this signal at least once, otherwise the initial Jingle
         * action cannot be sent.
         */
        void updated();
        void failed(); // transport failed for whatever reason. aborted for example. _state will be State::Finished
        void stateChanged();

    protected:
        // Only transports that actually implement native protection may
        // accept Required. Reuse this storage/immutability check in overrides.
        bool configureEncryptionPolicy(EncryptionPolicy policy);

        /// Just updates state and signals about the change. No logic is attached to the new state.
        void setState(State newState);

        /// Where the user already gave his consent to transfer data. (one exception: State::Finished)
        bool wasAccepted() const;

        /// Called in the end of life to trigger final events
        void onFinish(Reason::Condition condition, const QString &message = QString(),
                      FailureDisposition disposition = FailureDisposition::TryNextTransport);
        void onSecurityFailure(const QString &message)
        {
            onFinish(Reason::SecurityError, message, FailureDisposition::AbortContent);
        }

        /**
         * @brief notifyIncomingConnection checks all acceptors and return true if any accepted the connection
         * @return acceptance status
         */
        bool notifyIncomingConnection(Connection::Ptr) const;

        State                     _state     = State::Created;
        State                     _prevState = State::Created;
        Origin                    _creator   = Origin::None;
        TransportManagerPad      *_pad       = nullptr; // owner of this transport
        Reason                    _lastReason;
        FailureDisposition        failureDisposition_ = FailureDisposition::TryNextTransport;
        XMPP::Stanza::Error       _lastError;
        int                       _componentsCount = 1;
        QList<ConnectionAcceptor> _connectionAcceptors;

    private:
        friend class Application;
        std::optional<EncryptionPolicy> encryptionPolicy_;
        // Non-owning back-references. Several BUNDLE contents may use one transport.
        QSet<Application *> _applications;
        void                associate(Application *);
        void                disassociate(Application *);
    };

    // It's an available transports collection per application
    struct TransportSelector {
        virtual ~TransportSelector();
        // Allocate the most preferred transport from the set
        // Returned transport is removed from the list of available.
        virtual QPointer<Transport> getNextTransport() = 0;

        // Allocate alike transport (e.g. we have remote transport but instead want to use our
        // own of the same type and similar parameters)
        // Returned transport is removed from the list of available.
        virtual QPointer<Transport> getAlikeTransport(QPointer<Transport> alike) = 0;

        // Checks if replacement old with newer is possible (e.g. calls canReplace) and removes
        // the newer transport from the list of available.
        // Returns false if impossible.
        virtual bool replace(QPointer<Transport> old, QPointer<Transport> newer) = 0;

        // Put transport back to the set for future use
        virtual void backupTransport(QPointer<Transport>) = 0;

        // Where we can allocate another transport for a replacement
        virtual bool hasMoreTransports() const = 0;

        // Check where we can (still) use this transport for the application
        virtual bool hasTransport(QPointer<Transport>) const = 0;

        /*
            >0: transport `a` is more preferred than `b`
            <0: transport `a` is less preferred
            =0: it's essentially the same transport, so hardly a replacement.
        */
        virtual int compare(QPointer<Transport> a, QPointer<Transport> b) const = 0;

        // Returns false if it's impossible to replace old with newer for example if the newer is
        // not supported or already proven to be useless.
        // Default implementation checks is thew newer transport is among remaining or same as old
        virtual bool canReplace(QPointer<Transport> old, QPointer<Transport> newer);
    };

    class TransportManager : public QObject {
        Q_OBJECT
    public:
        TransportManager(QObject *parent = nullptr);

        // may show more features than Transport instance. For example some transports may work in both reliable and not
        // reliable modes
        virtual TransportFeatures features() const = 0;

        /// checks where the transport can make a connection with desired features while serving namespace `ns`
        virtual bool canMakeConnection(TransportFeatures desiredFeatures, const QString &ns = QString());
        virtual void setJingleManager(Manager *jm) = 0;

        // FIXME rename methods
        virtual QPointer<Transport>  newTransport(TransportManagerPad *pad, Origin creator) = 0;
        virtual TransportManagerPad *pad(Session *session)                                  = 0;
        // Additive, non-virtual helper so multi-namespace managers keep the
        // existing vtable and pads keep their existing object layout.
        TransportManagerPad *padForNamespace(Session *session, const QString &ns);

        // this method is supposed to gracefully close all related sessions as a preparation for plugin unload for
        // example
        virtual void closeAll(const QString &ns = QString());

        virtual QStringList ns() const;
        virtual QStringList discoFeatures() const = 0;
    signals:
        void abortAllRequested(); // mostly used by transport instances to abort immediately
    };

    // Optional interface for providers that offer multiple kinds of connection
    // per namespace. Keep the vtable of existing transport providers intact.
    class ProfiledTransportManager : public TransportManager {
    public:
        using TransportManager::TransportManager;

        virtual QList<TransportProfile> profiles(TransportFeatures requested, const QString &ns) const = 0;
        TransportFeatures features() const override;
        bool canMakeConnection(TransportFeatures requested, const QString &ns = QString()) override;
    };
}}

#endif
