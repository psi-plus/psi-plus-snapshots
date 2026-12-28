/*
 * client.cpp - IM Client
 * Copyright (C) 2003  Justin Karneges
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

//! \class XMPP::Client client.h
//! \brief Communicates with the XMPP network.  Start here.
//!
//!  Client controls an active XMPP connection.  It allows you to connect,
//!  authenticate, manipulate the roster, and send / receive messages and
//!  presence.  It is the centerpiece of this library, and all Tasks must pass
//!  through it.
//!
//!  For convenience, many Tasks are handled internally to Client (such as
//!  JT_Auth).  However, for accessing features beyond the basics provided by
//!  Client, you will need to manually invoke Tasks.  Fortunately, the
//!  process is very simple.
//!
//!  The entire Task system is heavily founded on Qt.  All Tasks have a parent,
//!  except for the root Task, and are considered QObjects.  By using Qt's RTTI
//!  facilities (QObject::sender(), QObject::isA(), etc), you can use a
//!  "fire and forget" approach with Tasks.
//!
//!  \code
//!  #include "client.h"
//!  using namespace XMPP;
//!
//!  ...
//!
//!  Client *client;
//!
//!  Session::Session()
//!  {
//!    client = new Client;
//!    connect(client, SIGNAL(handshaken()), SLOT(clientHandshaken()));
//!    connect(client, SIGNAL(authFinished(bool,int,QString)), SLOT(authFinished(bool,int,QString)));
//!    client->connectToHost("jabber.org");
//!  }
//!
//!  void Session::clientHandshaken()
//!  {
//!    client->authDigest("jabtest", "12345", "Psi");
//!  }
//!
//!  void Session::authFinished(bool success, int, const QString &err)
//!  {
//!    if(success)
//!      printf("Login success!");
//!    else
//!      printf("Login failed.  Here's why: %s\n", err.toLatin1());
//!  }
//!  \endcode

#include "filetransfer.h"
#include "httpfileupload.h"
#include "im.h"
#include "jingle-ft.h"
#include "jingle-ibb.h"
#include "jingle-ice.h"
#include "jingle-s5b.h"
#include "jingle-sxe.h"
#include "jingle.h"
#include "mucmanager.h"
#include "s5b.h"
#include "stundisco.h"
#include "tcpportreserver.h"
#include "xmpp/xmpp-core/protocol.h"
#include "xmpp_bitsofbinary.h"
#include "xmpp_caps.h"
#include "xmpp_carbons.h"
#include "xmpp_encryption.h"
#include "xmpp_externalservicediscovery.h"
#include "xmpp_hash.h"
#include "xmpp_ibb.h"
#include "xmpp_linklocalservice.h"
#include "xmpp_pubsub.h"
#include "xmpp_serverinfomanager.h"
#include "xmpp_tasks.h"
#include "xmpp_xmlcommon.h"

#include <QHash>
#include <QList>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>

#ifdef Q_OS_WIN
#define vsnprintf _vsnprintf
#endif

#define GROUPS_DELIMITER_TIMEOUT 10

namespace XMPP {
//----------------------------------------------------------------------------
// Client
//----------------------------------------------------------------------------
class Client::ClientPrivate {
public:
    ClientPrivate() { }

    QPointer<Stream>        stream;
    QPointer<JT_Roster>     pendingRosterDelimiter;
    QDomDocument            doc;
    Task                   *root = nullptr;
    QList<QPointer<Task>>   sessionTasks;
    QNetworkAccessManager  *qnam = nullptr;
    QString                 host, user, pass, resource;
    QString                 osName, osVersion, tzname, clientName, clientVersion;
    CapsSpec                 capsConfig, caps, serverCaps, announcedCaps;
    DiscoItem                capsDisco;
    QHash<QString, DiscoItem> publishedCaps;
    Status                   lastPresence;
    bool                     capsDirty         = true;
    bool                     presenceAdvertised = false;
    bool                     capsUpdatePending  = false;
    DiscoItem::Identity     identity;
    Features                features;
    QMap<QString, Features> extension_features;
    int                     tzoffset         = 0;
    bool                    useTzoffset      = false; // manual tzoffset is old way of doing utc<->local translations
    bool                    active           = false;
    bool                    capsOptimization = false; // don't send caps every time

    LiveRoster                             roster;
    ResourceList                           resourceList;
    CapsManager                           *capsman                  = nullptr;
    CarbonsManager                        *carbonsman               = nullptr;
    TcpPortReserver                       *tcpPortReserver          = nullptr;
    S5BManager                            *s5bman                   = nullptr;
    Jingle::S5B::Manager                  *jingleS5BManager         = nullptr;
    Jingle::IBB::Manager                  *jingleIBBManager         = nullptr;
    Jingle::ICE::Manager                  *jingleICEManager         = nullptr;
    IBBManager                            *ibbman                   = nullptr;
    BoBManager                            *bobman                   = nullptr;
    FileTransferManager                   *ftman                    = nullptr;
    ServerInfoManager                     *serverInfoManager        = nullptr;
    PubSubManager                         *pubSubManager            = nullptr;
    ExternalServiceDiscovery              *externalServiceDiscovery = nullptr;
    StunDiscoManager                      *stunDiscoManager         = nullptr;
    HttpFileUploadManager                 *httpFileUploadManager    = nullptr;
    Jingle::Manager                       *jingleManager            = nullptr;
    MucManager                            *mucManager               = nullptr;
    EncryptionManager                     *encryptionManager        = nullptr;
    Client::IncomingEncryptedStanzaHandler incomingEncryptedStanzaHandler;
    QSet<EncryptionJob *>                  pendingIncomingDecryptionJobs;
    const EncryptionMetadata              *currentEncryptionMetadata = nullptr;
    QDomElement                            currentDecryptedStanza;
    JT_PushMessage                        *pushMessage               = nullptr;
};

Client::Client(QObject *par) : QObject(par)
{
    d             = new ClientPrivate;
    d->mucManager = new MucManager(this);
    connect(d->mucManager, &MucManager::joined, this, &Client::groupChatJoined);
    connect(d->mucManager, &MucManager::left, this, &Client::groupChatLeft);
    connect(d->mucManager, &MucManager::presence, this, &Client::groupChatPresence);
    connect(d->mucManager, &MucManager::error, this, &Client::groupChatError);
    d->active        = false;
    d->osName        = "N/A";
    d->clientName    = "N/A";
    d->clientVersion = "0.0";

    d->root                              = new Task(this, true);
    d->encryptionManager                 = new EncryptionManager(this);
    const auto encryptionFeaturesChanged = [this](const QString &) { scheduleCapsUpdate(); };
    connect(d->encryptionManager, &EncryptionManager::methodRegistered, this, encryptionFeaturesChanged);
    connect(d->encryptionManager, &EncryptionManager::methodUnregistered, this, encryptionFeaturesChanged);
    connect(d->encryptionManager, &EncryptionManager::featuresChanged, this, &Client::scheduleCapsUpdate);

    d->s5bman = new S5BManager(this);
    connect(d->s5bman, SIGNAL(incomingReady()), SLOT(s5b_incomingReady()));

    d->ibbman = new IBBManager(this);
    connect(d->ibbman, SIGNAL(incomingReady()), SLOT(ibb_incomingReady()));

    d->bobman = new BoBManager(this);

    d->ftman = nullptr;

    d->capsman = new CapsManager(this);
    connect(d->capsman, &CapsManager::enabledChanged, this, &Client::scheduleCapsUpdate);

    d->serverInfoManager        = new ServerInfoManager(this);
    d->pubSubManager            = new PubSubManager(this);
    d->externalServiceDiscovery = new ExternalServiceDiscovery(this);
    d->stunDiscoManager         = new StunDiscoManager(this);
    d->httpFileUploadManager    = new HttpFileUploadManager(this);

    d->jingleManager = new Jingle::Manager(this);
    connect(d->jingleManager, &Jingle::Manager::discoFeaturesChanged, this, &Client::scheduleCapsUpdate);
    auto ft          = new Jingle::FileTransfer::Manager(this);
    d->jingleManager->registerApplication(ft);
    d->jingleS5BManager = new Jingle::S5B::Manager(d->jingleManager);
    d->jingleIBBManager = new Jingle::IBB::Manager(d->jingleManager);
    d->jingleICEManager = new Jingle::ICE::Manager(d->jingleManager);
    d->jingleManager->registerTransport(d->jingleS5BManager);
    d->jingleManager->registerTransport(d->jingleIBBManager);
    d->jingleManager->registerTransport(d->jingleICEManager);
    d->jingleManager->registerApplication(new Jingle::SXE::Manager(Jingle::SXE::NS_SVG_WHITEBOARD, this));
    d->jingleManager->registerTransport(new Jingle::SXE::TransportManager(d->jingleManager));
}

Client::~Client()
{
    // fprintf(stderr, "\tClient::~Client\n");
    // fflush(stderr);

    close(true);

    // Stop and destroy Jingle sessions while both its own managers and the
    // lower-level IBB/S5B infrastructure are still alive.
    delete d->jingleManager;
    d->jingleManager = nullptr;
    delete d->ftman;
    delete d->ibbman;
    delete d->s5bman;
    delete d->root;
    delete d;
    // fprintf(stderr, "\tClient::~Client\n");
}

void Client::connectToServer(ClientStream *s, const Jid &j, bool auth)
{
    d->stream = s;
    // connect(d->stream, SIGNAL(connected()), SLOT(streamConnected()));
    // connect(d->stream, SIGNAL(handshaken()), SLOT(streamHandshaken()));
    connect(d->stream, SIGNAL(error(int)), SLOT(streamError(int)));
    // connect(d->stream, SIGNAL(sslCertificateReady(QSSLCert)), SLOT(streamSSLCertificateReady(QSSLCert)));
    connect(d->stream, SIGNAL(readyRead()), SLOT(streamReadyRead()));
    // connect(d->stream, SIGNAL(closeFinished()), SLOT(streamCloseFinished()));
    connect(d->stream, SIGNAL(incomingXml(QString)), SLOT(streamIncomingXml(QString)));
    connect(d->stream, SIGNAL(outgoingXml(QString)), SLOT(streamOutgoingXml(QString)));
    connect(d->stream, SIGNAL(haveUnhandledFeatures()), SLOT(parseUnhandledStreamFeatures()));

    s->connectToServer(j, auth);
}

void Client::connectToStream(Stream *stream, const Jid &identity)
{
    if (!stream || !identity.isValid())
        return;
    if (d->stream)
        close(true);
    d->roster.clear();
    d->stream = stream;
    connect(stream, &Stream::readyRead, this, &Client::streamReadyRead);
    connect(stream, &Stream::error, this, &Client::streamError);
    connect(stream, &Stream::connectionClosed, this, [this] { close(true); });
    start(identity.domain(), identity.node(), QString(), identity.resource());
    if (auto *local = qobject_cast<LinkLocalService *>(stream)) {
        connect(local, &LinkLocalService::identityChanged, this, [this](const Jid &jid) {
            d->host = jid.domain();
            d->user = jid.node();
        });
        connect(local, &LinkLocalService::peerChanged, this,
                [this](const Jid &jid, const QString &name, const Status &status) {
                    RosterItem item;
                    item.setJid(jid);
                    item.setName(name);
                    item.setSubscription(Subscription(Subscription::Both));
                    importRosterItem(item);
                    ppPresence(jid, status);
                });
    }
}

void Client::start(const QString &host, const QString &user, const QString &pass, const QString &_resource)
{
    cancelRosterDelimiterRequest();
    // Only the handlers installed by start() belong to this session. Managers
    // and plugin tasks attached to rootTask() retain their normal lifetime.
    for (const auto &task : d->sessionTasks)
        delete task.data();
    d->sessionTasks.clear();
    d->resourceList.clear();
    d->presenceAdvertised = false;
    d->announcedCaps = {};
    d->publishedCaps.clear();
    // TODO
    d->host     = host;
    d->user     = user;
    d->pass     = pass;
    d->resource = _resource;

    Status stat;
    stat.setIsAvailable(false);
    d->resourceList += Resource(resource(), stat);

    JT_PushPresence *pp = new JT_PushPresence(rootTask());
    d->sessionTasks.append(pp);
    connect(pp, SIGNAL(subscription(Jid, QString, QString)), SLOT(ppSubscription(Jid, QString, QString)));
    connect(pp, SIGNAL(presence(Jid, Status)), SLOT(ppPresence(Jid, Status)));

    d->pushMessage = new JT_PushMessage(rootTask());
    d->sessionTasks.append(d->pushMessage);
    d->pubSubManager->setPushMessage(d->pushMessage);
    connect(d->pushMessage, SIGNAL(message(Message)), SLOT(pmMessage(Message)));
    d->carbonsman = new CarbonsManager(d->pushMessage);

    JT_PushRoster *pr = new JT_PushRoster(rootTask());
    d->sessionTasks.append(pr);
    connect(pr, SIGNAL(roster(Roster)), SLOT(prRoster(Roster)));

    d->sessionTasks.append(new JT_ServInfo(rootTask()));
    d->sessionTasks.append(new JT_PongServer(rootTask()));

    d->active = true;
}

void Client::setTcpPortReserver(TcpPortReserver *portReserver) { d->tcpPortReserver = portReserver; }

TcpPortReserver *Client::tcpPortReserver() const { return d->tcpPortReserver; }

void Client::setFileTransferEnabled(bool b)
{
    if (b == bool(d->ftman))
        return;
    if (b) {
        if (!d->ftman)
            d->ftman = new FileTransferManager(this);
    } else {
        if (d->ftman) {
            delete d->ftman;
            d->ftman = nullptr;
        }
    }
    scheduleCapsUpdate();
}

FileTransferManager *Client::fileTransferManager() const { return d->ftman; }

S5BManager *Client::s5bManager() const { return d->s5bman; }

Jingle::S5B::Manager *Client::jingleS5BManager() const { return d->jingleS5BManager; }

Jingle::IBB::Manager *Client::jingleIBBManager() const { return d->jingleIBBManager; }

Jingle::ICE::Manager *Client::jingleICEManager() const { return d->jingleICEManager; }

IBBManager *Client::ibbManager() const { return d->ibbman; }

BoBManager *Client::bobManager() const { return d->bobman; }

CapsManager *Client::capsManager() const { return d->capsman; }

void Client::setCapsOptimizationAllowed(bool allowed) { d->capsOptimization = allowed; }

bool Client::capsOptimizationAllowed() const
{
    if (d->capsOptimization && d->active && caps() == d->announcedCaps
        && d->serverInfoManager->serverFeatures().hasCapsOptimize()) {
        auto it = d->resourceList.find(d->resource);
        return it != d->resourceList.end() && it->status().isAvailable();
    }
    return false;
}

ServerInfoManager *Client::serverInfoManager() const { return d->serverInfoManager; }

PubSubManager *Client::pubSubManager() const { return d->pubSubManager; }

ExternalServiceDiscovery *Client::externalServiceDiscovery() const { return d->externalServiceDiscovery; }

StunDiscoManager *Client::stunDiscoManager() const { return d->stunDiscoManager; }

HttpFileUploadManager *Client::httpFileUploadManager() const { return d->httpFileUploadManager; }

Jingle::Manager *Client::jingleManager() const { return d->jingleManager; }

bool Client::isActive() const { return d->active; }

CarbonsManager *Client::carbonsManager() const { return d->carbonsman; }

JT_PushMessage *Client::pushMessage() const { return d->pushMessage; }

QString Client::groupChatPassword(const QString &host, const QString &room) const
{
    return d->mucManager->password(host, room);
}

void Client::groupChatChangeNick(const QString &host, const QString &room, const QString &nick, const Status &status)
{
    d->mucManager->changeNick(host, room, nick, status);
}

bool Client::groupChatJoin(const QString &host, const QString &room, const QString &nick, const QString &password,
                           int maxchars, int maxstanzas, int seconds, const QDateTime &since, const Status &status)
{
    return d->mucManager->join(host, room, nick, password, maxchars, maxstanzas, seconds, since, status);
}

void Client::groupChatSetStatus(const QString &host, const QString &room, const Status &status)
{
    d->mucManager->setStatus(host, room, status);
}

void Client::groupChatLeave(const QString &host, const QString &room, const QString &reason)
{
    d->mucManager->leave(host, room, reason);
}

void Client::groupChatLeaveAll(const QString &reason) { d->mucManager->leaveAll(reason); }

QString Client::groupChatNick(const QString &host, const QString &room) const
{
    return d->mucManager->nick(host, room);
}

QDomDocument Client::archivedGroupchatEcho(const QDomElement &stanza, const QString &archiveId) const
{
    return d->mucManager->archivedEcho(stanza, archiveId);
}

/*void Client::start()
{
    if(d->stream->old()) {
        // old has no activation step
        d->active = true;
        activated();
    }
    else {
        // TODO: IM session
    }
}*/

// TODO: fast close
void Client::close(bool)
{
    // fprintf(stderr, "\tClient::close\n");
    // fflush(stderr);

    if (d->stream) {
        d->stream->disconnect(this);
        d->stream->close();
        d->stream = nullptr;
    }
    cancelPendingDecryptionJobs();
    emit disconnected();
    cleanup(); // TODO wait till stream writes all data to the socket
}

void Client::cancelPendingDecryptionJobs()
{
    // Each stanza has an independent job; disconnect cancels them all.
    // Destroy the jobs now, not in a later event-loop iteration.
    d->encryptionManager->resetLiveMessages();
    auto pending = std::move(d->pendingIncomingDecryptionJobs);
    d->pendingIncomingDecryptionJobs.clear();
    qDeleteAll(pending);
}

void Client::cleanup()
{
    d->active = false;
    cancelRosterDelimiterRequest();
    d->presenceAdvertised = false;
    d->announcedCaps = {};
    d->publishedCaps.clear();
    // d->authed = false;
    d->mucManager->clear();
}

/*void Client::continueAfterCert()
{
    d->stream->continueAfterCert();
}

void Client::streamConnected()
{
    connected();
}

void Client::streamHandshaken()
{
    handshaken();
}*/

void Client::streamError(int)
{
    // StreamError e = err;
    // error(e);

    // if(!e.isWarning()) {
    cancelPendingDecryptionJobs();
    emit disconnected();
    cleanup();
    //}
} // namespace XMPP

/*void Client::streamSSLCertificateReady(const QSSLCert &cert)
{
    sslCertReady(cert);
}

void Client::streamCloseFinished()
{
    closeFinished();
}*/

void Client::streamReadyRead()
{
    // fprintf(stderr, "\tClientStream::streamReadyRead\n");
    // fflush(stderr);

    while (d->stream && d->stream->stanzaAvailable()) {
        Stanza s = d->stream->read();

        QString out = s.toString();
        debug(QString("Client: incoming: [\n%1]\n").arg(out));
        emit xmlIncoming(out);

        QDomElement x = s.element();
        distribute(x);
    }
}

void Client::streamIncomingXml(const QString &s)
{
    QString str = s;
    if (str.at(str.length() - 1) != '\n')
        str += '\n';
    emit xmlIncoming(str);
}

void Client::streamOutgoingXml(const QString &s)
{
    QString str = s;
    if (str.at(str.length() - 1) != '\n')
        str += '\n';
    emit xmlOutgoing(str);
}

void Client::parseUnhandledStreamFeatures()
{
    auto *stream = qobject_cast<ClientStream *>(d->stream.data());
    if (!stream)
        return;
    QList<QDomElement> nl = stream->unhandledFeatures();
    for (const QDomElement &e : std::as_const(nl)) {
        if (e.localName() == "c" && e.namespaceURI() == NS_CAPS) {
            d->serverCaps = CapsSpec::fromXml(e);
            if (d->capsman->isEnabled()) {
                d->capsman->updateCaps(Jid(stream->jid().domain()), d->serverCaps);
            }
        }
    }
}

void Client::debug(const QString &str) { emit debugText(str); }

QString Client::genUniqueId()
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 11, 0)
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
#else
    auto s = QUuid::createUuid().toString();
    return s.mid(1, s.size() - 2);
#endif
}

Task *Client::rootTask() { return d->root; }

QDomDocument *Client::doc() const { return &d->doc; }

void Client::setIncomingEncryptedStanzaHandler(IncomingEncryptedStanzaHandler handler)
{
    d->incomingEncryptedStanzaHandler = std::move(handler);
}

static EncryptionJob *missingEncryptionSession(EncryptionManager *registry, const QString &methodId)
{
    auto *job = new EncryptionJob(registry);
    job->fail(EncryptionJob::Error::NoSession,
              QStringLiteral("Cannot start an encryption session for method %1").arg(methodId));
    return job;
}

static bool isDirectChat(const QDomElement &xml)
{
    const auto type = xml.attribute(QStringLiteral("type"));
    return xml.tagName() == QLatin1String("message")
        && (type.isEmpty() || type == QLatin1String("normal") || type == QLatin1String("chat"));
}

EncryptionJob *Client::decryptIncoming(const QDomElement &xml, EncryptionMethod *method, const EncryptionContext &context,
                                        EncryptionSessionPurpose purpose)
{
    const auto methodId = method->id();
    const auto decrypt = [&] {
        auto *job = d->incomingEncryptedStanzaHandler
            ? d->incomingEncryptedStanzaHandler(xml, methodId, context, purpose) : nullptr;
        return job ? job : missingEncryptionSession(d->encryptionManager, methodId);
    };
    const bool direct = purpose == EncryptionSessionPurpose::Message;
    if ((!direct && purpose != EncryptionSessionPurpose::Carbon) || !isDirectChat(xml) || context.isArchiveReplay())
        return decrypt();
    const Jid from(xml.attribute(QStringLiteral("from")));
    const Jid to(xml.attribute(QStringLiteral("to")));
    if (from.resource().isEmpty() || !from.compare(jid(), false)
        || !(to.compare(jid(), false) || (direct && !xml.hasAttribute(QStringLiteral("to")))))
        return decrypt();
    // The carbon wrapper was validated by CarbonsManager before this call.
    const bool received = direct || xml.parentNode().parentNode().toElement().tagName() == QLatin1String("received");
    return d->encryptionManager->receiveSelfMessage(from, xml, method, received, decrypt);
}

void Client::distribute(const QDomElement &x)
{
    static QString fromAttr(QStringLiteral("from"));
    if (x.hasAttribute(fromAttr)) {
        Jid j(x.attribute(fromAttr));
        if (!j.isValid()) {
            debug("Client: bad 'from' JID\n");
            return;
        }
    }

    if (auto method = d->encryptionManager->methodForStanza(x)) {
        const bool groupchat = x.attribute(QStringLiteral("type")) == QLatin1String("groupchat");
        const Jid  occupant(x.attribute(QStringLiteral("from")));
        const Jid  room(occupant.bare());
        const auto delays = childElementsByTagNameNS(x, QStringLiteral("urn:xmpp:delay"), QStringLiteral("delay"));
        const auto delay  = delays.size() == 1 ? delays.at(0).toElement() : QDomElement();
        const bool archiveReplay = groupchat && d->mucManager->acceptsMessage(occupant)
            && delay.attribute(QStringLiteral("from")) == room.bare()
            && QDateTime::fromString(delay.attribute(QStringLiteral("stamp")), Qt::ISODate).isValid();
        // Deliver failed historical messages with their original identity,
        // but never dispatch unauthenticated body, references or extensions.
        // Retain the owner document until the asynchronous job completes.
        const auto deliverFailure
            = [this, x, archiveReplay, document = x.ownerDocument()](
                  const QString &methodId, EncryptionJob::Error error) {
                  Q_UNUSED(document);
                  if (!archiveReplay || error == EncryptionJob::Error::Cancelled
                      || error == EncryptionJob::Error::DuplicateMessage)
                      return;
                  Message envelope;
                  if (!envelope.fromStanza(Stanza::fromXml(x)) || !d->mucManager->acceptsMessage(envelope.from()))
                      return;
                  Message failed(envelope.to());
                  failed.setFrom(envelope.from());
                  failed.setType(Message::Type::Groupchat);
                  failed.setTimeStamp(envelope.timeStamp());
                  failed.setSpooled(true);
                  failed.setId(envelope.id());
                  failed.setOriginId(envelope.originId());
                  failed.setStanzaIds(envelope.stanzaIds());
                  failed.setOccupantId(envelope.occupantId());
                  failed.setProcessingHints(envelope.processingHints());
                  failed.setWasEncrypted(true);
                  failed.setEncryptionProtocol(methodId);
                  failed.setDecryptionFailure(error == EncryptionJob::Error::NoRecipients
                                                  ? Message::DecryptionFailure::NotForThisDevice
                                                  : Message::DecryptionFailure::Failed);
                  emit messageReceived(failed);
              };
        if (groupchat && archiveReplay) {
            const auto confirmed = archivedGroupchatEcho(x);
            if (!confirmed.isNull()) {
                EncryptionMetadata metadata;
                metadata.methodId = method->id();
                metadata.sender   = jid().bare();
                metadata.details.insert(QStringLiteral("archiveReplay"), true);
                metadata.details.insert(QStringLiteral("localMucEcho"), true);
                distributeDecrypted(confirmed.documentElement(), &metadata);
                return;
            }
        }
        if (groupchat && !archiveReplay) {
            auto echo = d->mucManager->resolveEncryptedEcho(x, method->id());
            switch (echo.disposition) {
            case MucManager::EchoDisposition::Delivered:
                distributeDecrypted(echo.plaintext.documentElement(), &echo.metadata);
                return;
            case MucManager::EchoDisposition::Duplicate:
                return;
            case MucManager::EchoDisposition::NotEcho:
                break;
            }
        }
        EncryptionContext context;
        if (groupchat && method->groupchatRequirements().testFlag(EncryptionMethod::NonAnonymous)) {
            // Historical nicknames must not be resolved against the current roster.
            Jid real;
            if (archiveReplay) {
                const auto ns    = QStringLiteral("http://jabber.org/protocol/muc#user");
                const auto users = childElementsByTagNameNS(x, ns, QStringLiteral("x"));
                const auto items = users.size() == 1
                    ? childElementsByTagNameNS(users.at(0).toElement(), ns, QStringLiteral("item"))
                    : XDomNodeList();
                if (items.size() == 1)
                    real = Jid(items.at(0).toElement().attribute(QStringLiteral("jid")));
            } else {
                real = d->mucManager->realJid(occupant);
            }
            // A room's join history may omit muc#user, even for a
            // non-anonymous room. Let the application restore a previously
            // authenticated local projection before requiring a sender JID
            // for actual decryption. Never infer the historical JID from nick.
            if ((!real.isValid() || real.node().isEmpty()) && !archiveReplay) {
                emit stanzaDecryptionFailed(
                    method->id(), occupant, EncryptionJob::Error::AuthenticationFailed,
                    QStringLiteral("No authenticated real JID for MUC sender %1").arg(occupant.full()), {});
                return;
            }
            if (real.isValid() && !real.node().isEmpty())
                context.options.insert(QStringLiteral("mucRealSender"), real.bare());
        }
        if (archiveReplay)
            context.setArchiveReplay();
        const Jid      peer(x.attribute(QStringLiteral("from")));
        const auto     purpose = x.tagName() != QLatin1String("message") ? EncryptionSessionPurpose::Protocol
                : x.attribute(QStringLiteral("type")) == QLatin1String("groupchat") ? EncryptionSessionPurpose::Groupchat
                                                                                    : EncryptionSessionPurpose::Message;
        auto *job = decryptIncoming(x, method, context, purpose);
        if (!job)
            return;
        const QString methodId = method->id();
        const QPointer<EncryptionMethod> methodGuard(method);
        auto          finish   = [this, job, methodId, peer, archiveReplay, deliverFailure, methodGuard, x]() {
            d->pendingIncomingDecryptionJobs.remove(job);
            auto metadata = job->metadata();
            if (archiveReplay)
                metadata.details.insert(QStringLiteral("archiveReplay"), true);
            if (job->success()) {
                distributeDecrypted(job->stanza(), &metadata);
            } else if (job->error() != EncryptionJob::Error::DuplicateMessage
                       && job->error() != EncryptionJob::Error::Cancelled
                       && !(job->error() == EncryptionJob::Error::NoRecipients && methodGuard
                            && methodGuard->isProtocolOnlyStanza(x))) {
                // A device-specific key-management packet may reach a sibling
                // resource after disconnect or via server routing. Only ignore
                // missing keys for a wire format that rules out user content.
                debug(QStringLiteral("Client: %1 stanza decryption failed: %2").arg(methodId, job->errorString()));
                emit stanzaDecryptionFailed(methodId, peer, job->error(), job->errorString(), metadata);
                deliverFailure(methodId, job->error());
            }
            job->deleteLater();
        };
        if (job->isFinished()) {
            finish();
        } else {
            d->pendingIncomingDecryptionJobs.insert(job);
            connect(job, &QObject::destroyed, this, [this, job] { d->pendingIncomingDecryptionJobs.remove(job); });
            connect(job, &EncryptionJob::finished, this, finish);
        }
        return;
    }

    if (distributeEncryptedCarbon(x))
        return;

    distributeDecrypted(x, nullptr);
}

bool Client::distributeEncryptedCarbon(const QDomElement &x)
{
    if (!d->carbonsman || !d->encryptionManager || x.tagName() != QLatin1String("message"))
        return false;

    const auto forwarded = d->carbonsman->forwardedMessage(x);
    if (forwarded.isNull())
        return false;

    auto *method = d->encryptionManager->methodForStanza(forwarded);
    if (!method)
        return false;

    const Jid         forwardedFrom(forwarded.attribute(QStringLiteral("from")));
    const Jid         forwardedTo(forwarded.attribute(QStringLiteral("to")));
    const Jid         peer = forwardedFrom.bare() == jid().bare() ? forwardedTo : forwardedFrom;
    EncryptionContext context;
    context.options.insert(QStringLiteral("forwardedCarbon"), true);
    auto *job = decryptIncoming(forwarded, method, context, EncryptionSessionPurpose::Carbon);
    if (!job)
        return true;
    const QString     methodId = method->id();
    const QDomElement original = x;
    const QPointer<EncryptionMethod> methodGuard(method);
    auto              finish   = [this, job, methodId, original, peer, methodGuard, forwarded]() {
        d->pendingIncomingDecryptionJobs.remove(job);
        if (!job->success()) {
            // Live delivery, carbons and archive replay can share a receive
            // key. A replay is not an application error. Other failures are
            // reported without dispatching unauthenticated fallback content.
            if (job->error() != EncryptionJob::Error::DuplicateMessage
                && job->error() != EncryptionJob::Error::Cancelled
                && !(job->error() == EncryptionJob::Error::NoRecipients && methodGuard
                     && methodGuard->isProtocolOnlyStanza(forwarded))) {
                debug(QStringLiteral("Client: %1 forwarded carbon decryption failed: %2")
                          .arg(methodId, job->errorString()));
                emit stanzaDecryptionFailed(methodId, peer, job->error(), job->errorString(), job->metadata());
            }
            job->deleteLater();
            return;
        }

        QDomDocument document;
        auto         carbon = document.importNode(original, true).toElement();
        document.appendChild(carbon);
        auto encryptedForwarded = d->carbonsman->forwardedMessage(carbon);
        if (encryptedForwarded.isNull()) {
            debug(QStringLiteral("Client: could not locate forwarded carbon after cloning"));
            job->deleteLater();
            return;
        }

        const auto decrypted = document.importNode(job->stanza(), true).toElement();
        encryptedForwarded.parentNode().replaceChild(decrypted, encryptedForwarded);
        distributeDecrypted(carbon, &job->metadata(), decrypted);
        job->deleteLater();
    };
    if (job->isFinished()) {
        finish();
    } else {
        d->pendingIncomingDecryptionJobs.insert(job);
        connect(job, &QObject::destroyed, this, [this, job] { d->pendingIncomingDecryptionJobs.remove(job); });
        connect(job, &EncryptionJob::finished, this, finish);
    }
    return true;
}

void Client::distributeDecrypted(const QDomElement &x, const EncryptionMetadata *metadata,
                                 const QDomElement &decryptedStanza)
{
    // Encryption backends may consume protocol-management stanzas (for example
    // OMEMO empty key-exchange/heartbeat messages) without exposing them as
    // application messages.  They are still authenticated/decrypted first.
    if (metadata && metadata->protocolOnly)
        return;

    const auto previousMetadata = d->currentEncryptionMetadata;
    const auto previousStanza   = d->currentDecryptedStanza;
    d->currentEncryptionMetadata = metadata;
    d->currentDecryptedStanza = metadata ? (decryptedStanza.isNull() ? x : decryptedStanza) : QDomElement();
    const bool handled = rootTask()->take(x);
    d->currentDecryptedStanza = previousStanza;
    d->currentEncryptionMetadata = previousMetadata;

    if (!handled && (x.attribute("type") == "get" || x.attribute("type") == "set")) {
        debug("Client: Unrecognized IQ.\n");

        QDomElement reply = createIQ(doc(), "error", x.attribute("from"), x.attribute("id"));
        for (QDomNode n = x.firstChild(); !n.isNull(); n = n.nextSibling())
            reply.appendChild(n.cloneNode());

        QDomElement error = doc()->createElement("error");
        error.setAttribute("type", "cancel");
        reply.appendChild(error);
        error.appendChild(doc()->createElementNS(QLatin1String("urn:ietf:params:xml:ns:xmpp-stanzas"),
                                                 QLatin1String("feature-not-implemented")));

        if (metadata)
            replyEncrypted(reply, *metadata);
        else
            send(reply);
    }
}

void Client::send(const QDomElement &x) { sendStanza(x); }

bool Client::sendStanza(const QDomElement &x)
{
    const auto stream = d->stream;
    const auto stanza = prepareOutgoingStanza(x, stream.data());
    if (stanza.isNull())
        return false;
    stream->write(stanza);
    return true;
}

Stanza Client::prepareOutgoingStanza(const QDomElement &x, Stream *expected)
{
    const QPointer<Client> self(this);
    const QPointer<Stream> stream(expected);
    if (!stream || d->stream != stream)
        return {};

    QDomElement e = addCorrectNS(x);
    if (stream->createStanza(e).isNull())
        return {};
    emit stanzaElementOutgoing(e);
    if (!self || !stream || d->stream != stream || e.isNull())
        return {};
    const auto stanza = stream->createStanza(e);
    if (stanza.isNull())
        return {};
    const auto out = stanza.toString();
    debug(QStringLiteral("Client: outgoing: [\n%1]\n").arg(out));
    if (!self || !stream || d->stream != stream)
        return {};
    emit xmlOutgoing(out);
    if (!self || !stream || d->stream != stream)
        return {};
    return stanza;
}

void Client::send(const QString &str)
{
    if (!d->stream)
        return;

    debug(QString("Client: outgoing: [\n%1]\n").arg(str));
    emit xmlOutgoing(str);
    if (auto *stream = qobject_cast<ClientStream *>(d->stream.data()))
        stream->writeDirect(str);
    else {
        QDomDocument document;
        if (XMLHelper::parseDocument(document, str))
            send(document.documentElement());
    }
}

EncryptionJob *Client::sendEncrypted(const QDomElement &stanza, const QString &methodId,
                                     const EncryptionContext &context)
{
    // A method-only call is explicitly transient. Conversation and Jingle
    // owners pass their own session when they need it to survive an operation.
    auto *session = d->encryptionManager->startSession(methodId, EncryptionMethod::XmppStanza, context);
    if (!session)
        return missingEncryptionSession(d->encryptionManager, methodId);
    auto *job = sendEncrypted(stanza, session, context);
    session->close();
    return job;
}

EncryptionJob *Client::sendEncrypted(const QDomElement &stanza, EncryptedSession *session,
                                     const EncryptionContext &operation)
{
    if (!hasStream()) {
        auto *job = new EncryptionJob(d->encryptionManager);
        job->fail(EncryptionJob::Error::NetworkError, QStringLiteral("No active XMPP stream"));
        return job;
    }
    if (!session)
        return missingEncryptionSession(d->encryptionManager, {});
    const auto stream = d->stream;
    // Only messages need an echo projection; raw protocol stanzas do not.
    QDomDocument original;
    if ((stanza.localName().isEmpty() ? stanza.tagName() : stanza.localName()) == QLatin1String("message")
        && stanza.attribute(QStringLiteral("type")) == QLatin1String("groupchat"))
        original.appendChild(original.importNode(stanza, true));
    auto *job = session->encrypt(stanza, operation);
    const auto finish = [this, job, original, stream] {
        if (!job->success()) {
            debug(QStringLiteral("Client: outgoing stanza encryption failed: %1").arg(job->errorString()));
            return;
        }
        const auto metadata = original.isNull() ? EncryptionMetadata {} : job->metadata();
        const auto outgoing = prepareOutgoingStanza(job->stanza(), stream.data());
        if (outgoing.isNull())
            return;
        // Register MUC echo only after outgoing hooks accept the stanza.
        // The transport may synchronously deliver the echo during write.
        if (!original.isNull())
            d->mucManager->rememberEncryptedEcho(original.documentElement(), metadata);
        else if (isDirectChat(outgoing.element())
                 && Jid(outgoing.element().attribute(QStringLiteral("to"))).compare(jid(), false))
            d->encryptionManager->rememberSelfSend(jid(), outgoing.element(), job->metadata());
        stream->write(outgoing);
    };
    if (job->isFinished())
        finish();
    else
        connect(job, &EncryptionJob::finished, this, finish);
    return job;
}

EncryptionJob *Client::replyEncrypted(const QDomElement &stanza, const EncryptionMetadata &metadata)
{
    EncryptionContext context;
    if (!metadata.sender.isEmpty())
        context.recipients.append(metadata.sender);
    context.replyTo = metadata;
    return sendEncrypted(stanza, metadata.methodId, context);
}

/* drops any pending outgoing xml elements */
void Client::clearSendQueue()
{
    if (auto *stream = qobject_cast<ClientStream *>(d->stream.data()))
        stream->clearSendQueue();
    else if (auto *local = qobject_cast<LinkLocalService *>(d->stream.data()))
        local->clearSendQueue();
}

bool Client::hasStream() const { return !!d->stream; }

Stream &Client::stream() { return *(d->stream.data()); }

QString Client::streamBaseNS() const
{
    // Tasks can complete with a parsed error after the stream has gone away.
    return d->stream ? d->stream->baseNS() : QStringLiteral("jabber:client");
}

const LiveRoster &Client::roster() const { return d->roster; }

const ResourceList &Client::resourceList() const { return d->resourceList; }

bool Client::isSessionRequired() const
{
    const auto *stream = qobject_cast<ClientStream *>(d->stream.data());
    return stream && !stream->old() && stream->streamFeatures().session_required;
}

QString Client::host() const { return d->host; }

QString Client::user() const { return d->user; }

QString Client::pass() const { return d->pass; }

QString Client::resource() const { return d->resource; }

Jid Client::jid() const
{
    QString s;
    if (!d->user.isEmpty())
        s += d->user + '@';
    s += d->host;
    if (!d->resource.isEmpty()) {
        s += '/';
        s += d->resource;
    }

    return Jid(s);
}

void Client::setNetworkAccessManager(QNetworkAccessManager *qnam) { d->qnam = qnam; }

QNetworkAccessManager *Client::networkAccessManager() const { return d->qnam; }

void Client::ppSubscription(const Jid &j, const QString &s, const QString &n) { emit subscription(j, s, n); }

void Client::ppPresence(const Jid &j, const Status &s)
{
    if (!s.hasError()) {
        QPointer<Client> guard(this);
        emit             presenceReceived(j, s);
        if (!guard)
            return;
    }
    if (s.isAvailable())
        debug(QString("Client: %1 is available.\n").arg(j.full()));
    else
        debug(QString("Client: %1 is unavailable.\n").arg(j.full()));

    if (d->mucManager->handlePresence(j, s))
        return;

    if (s.hasError()) {
        emit presenceError(j, s.errorCode(), s.errorString());
        return;
    }

    // is it me?
    if (j.compare(jid(), false)) {
        updateSelfPresence(j, s);
    } else {
        // update all relavent roster entries
        for (LiveRoster::Iterator it = d->roster.begin(); it != d->roster.end(); ++it) {
            LiveRosterItem &i = *it;

            if (!i.jid().compare(j, false))
                continue;

            // roster item has its own resource?
            if (!i.jid().resource().isEmpty()) {
                if (i.jid().resource() != j.resource())
                    continue;
            }

            updatePresence(&i, j, s);
        }
    }
}

void Client::updateSelfPresence(const Jid &j, const Status &s)
{
    ResourceList::Iterator rit   = d->resourceList.find(j.resource());
    bool                   found = rit != d->resourceList.end();

    // unavailable?  remove the resource
    if (!s.isAvailable()) {
        if (found) {
            debug(QString("Client: Removing self resource: name=[%1]\n").arg(j.resource()));
            (*rit).setStatus(s);
            emit resourceUnavailable(j, *rit);
            d->resourceList.erase(rit);
        }
    }
    // available?  add/update the resource
    else {
        Resource r;
        if (!found) {
            r = Resource(j.resource(), s);
            d->resourceList += r;
            debug(QString("Client: Adding self resource: name=[%1]\n").arg(j.resource()));
        } else {
            (*rit).setStatus(s);
            r = *rit;
            debug(QString("Client: Updating self resource: name=[%1]\n").arg(j.resource()));
        }

        emit resourceAvailable(j, r);
    }
}

void Client::updatePresence(LiveRosterItem *i, const Jid &j, const Status &s)
{
    ResourceList::Iterator rit   = i->resourceList().find(j.resource());
    bool                   found = rit != i->resourceList().end();

    // unavailable?  remove the resource
    if (!s.isAvailable()) {
        if (found) {
            (*rit).setStatus(s);
            debug(QString("Client: Removing resource from [%1]: name=[%2]\n").arg(i->jid().full(), j.resource()));
            emit resourceUnavailable(j, *rit);
            i->resourceList().erase(rit);
            i->setLastUnavailableStatus(s);
        } else {
            // create the resource just for the purpose of emit
            Resource r = Resource(j.resource(), s);
            i->resourceList() += r;
            rit = i->resourceList().find(j.resource());
            emit resourceUnavailable(j, *rit);
            i->resourceList().erase(rit);
            i->setLastUnavailableStatus(s);
        }
    }
    // available?  add/update the resource
    else {
        Resource r;
        if (!found) {
            r = Resource(j.resource(), s);
            i->resourceList() += r;
            debug(QString("Client: Adding resource to [%1]: name=[%2]\n").arg(i->jid().full(), j.resource()));
        } else {
            (*rit).setStatus(s);
            r = *rit;
            debug(QString("Client: Updating resource to [%1]: name=[%2]\n").arg(i->jid().full(), j.resource()));
        }

        emit resourceAvailable(j, r);
    }
}

void Client::pmMessage(const Message &m)
{
    debug(QString("Client: Message from %1\n").arg(m.from().full()));

    // bits of binary. we can't do this in Message, since it knows nothing about Client
    auto const &dataList = m.bobDataList();
    for (const BoBData &b : dataList) {
        d->bobman->append(b);
    }

    if (!m.ibbData().data.isEmpty()) {
        d->ibbman->takeIncomingData(m.from(), m.id(), m.ibbData(), Stanza::Message);
    }

    if (m.type() != Message::Type::Groupchat || d->mucManager->acceptsMessage(m.from()))
        emit messageReceived(m);
}

void Client::prRoster(const Roster &r) { importRoster(r); }

void Client::cancelRosterDelimiterRequest()
{
    if (auto *task = d->pendingRosterDelimiter.data()) {
        d->pendingRosterDelimiter.clear();
        disconnect(task, nullptr, this, nullptr);
        task->safeDelete();
    }
}

void Client::rosterRequest(bool withGroupsDelimiter)
{
    if (!d->active || !hasStream())
        return;

    cancelRosterDelimiterRequest();
    if (!withGroupsDelimiter) {
        requestRoster();
        return;
    }

    // Clients that interpret XEP-0083 group names need the delimiter before
    // importing the roster. Clients with a local policy can skip this IQ.
    auto *task = new JT_Roster(rootTask());
    d->pendingRosterDelimiter = task;
    connect(task, &JT_Roster::finished, this, [this, task] {
        if (d->pendingRosterDelimiter != task || !d->active || !hasStream()
            || (!task->success() && task->statusCode() == Task::ErrDisc))
            return;

        if (task->success()) {
            d->roster.setGroupsDelimiter(task->groupsDelimiter());
            QPointer<Client> guard(this);
            emit rosterGroupsDelimiterRequestFinished(task->groupsDelimiter());
            if (!guard)
                return;
        }
        // Signal handlers may have closed/restarted the session or requested
        // a new roster. Never start a second request for the previous session.
        if (d->pendingRosterDelimiter != task)
            return;
        d->pendingRosterDelimiter.clear();
        requestRoster();
    });
    task->getGroupsDelimiter();
    // Some servers never answer Private XML Storage queries.
    task->setTimeout(GROUPS_DELIMITER_TIMEOUT);
    task->go(true);
}

void Client::requestRoster()
{
    auto *task = new JT_Roster(rootTask());
    connect(task, &JT_Roster::finished, this, &Client::slotRosterRequestFinished);
    task->get();
    d->roster.flagAllForDelete(); // mod_groups patch
    task->go(true);
}

void Client::slotRosterRequestFinished()
{
    JT_Roster *r = static_cast<JT_Roster *>(sender());
    // on success, let's take it
    if (r->success()) {
        // d->roster.flagAllForDelete(); // mod_groups patch

        importRoster(r->roster());

        for (LiveRoster::Iterator it = d->roster.begin(); it != d->roster.end();) {
            LiveRosterItem &i = *it;
            if (i.flagForDelete()) {
                emit rosterItemRemoved(i);
                it = d->roster.erase(it);
            } else
                ++it;
        }
    } else {
        // don't report a disconnect.  Client::error() will do that.
        if (r->statusCode() == Task::ErrDisc)
            return;
    }

    // report success / fail
    emit rosterRequestFinished(r->success(), r->statusCode(), r->statusString());
}

void Client::importRoster(const Roster &r)
{
    emit beginImportRoster();
    for (const auto &item : r) {
        importRosterItem(item);
    }
    emit endImportRoster();
}

void Client::importRosterItem(const RosterItem &item)
{
    QString substr;
    switch (item.subscription().type()) {
    case Subscription::Both:
        substr = "<-->";
        break;
    case Subscription::From:
        substr = "  ->";
        break;
    case Subscription::To:
        substr = "<-  ";
        break;
    case Subscription::Remove:
        substr = "xxxx";
        break;
    case Subscription::None:
    default:
        substr = "----";
        break;
    }

    QString dstr, str = QString::asprintf("  %s %-32s", qPrintable(substr), qPrintable(item.jid().full()));
    if (!item.name().isEmpty())
        str += QString(" [") + item.name() + "]";
    str += '\n';

    // Remove
    if (item.subscription().type() == Subscription::Remove) {
        LiveRoster::Iterator it = d->roster.find(item.jid());
        if (it != d->roster.end()) {
            emit rosterItemRemoved(*it);
            d->roster.erase(it);
        }
        dstr = "Client: (Removed) ";
    }
    // Add/Update
    else {
        LiveRoster::Iterator it = d->roster.find(item.jid());
        if (it != d->roster.end()) {
            LiveRosterItem &i = *it;
            i.setFlagForDelete(false);
            i.setRosterItem(item);
            emit rosterItemUpdated(i);
            dstr = "Client: (Updated) ";
        } else {
            LiveRosterItem i(item);
            d->roster += i;

            // signal it
            emit rosterItemAdded(i);
            dstr = "Client: (Added)   ";
        }
    }

    debug(dstr + str);
}

void Client::sendMessage(Message &m)
{
    JT_Message *j = new JT_Message(rootTask(), m);
    j->go(true);
}

EncryptionJob *Client::sendMessageEncrypted(Message &m, const QString &methodId, const EncryptionContext &inputContext)
{
    if (!hasStream()) {
        auto *job = new EncryptionJob(d->encryptionManager);
        job->fail(EncryptionJob::Error::NetworkError, QStringLiteral("No active XMPP stream"));
        return job;
    }
    EncryptionContext context = inputContext;
    if (context.recipients.isEmpty() && !m.to().isEmpty())
        context.recipients.append(m.to());
    auto *session = d->encryptionManager->startSession(methodId, EncryptionMethod::XmppStanza, context);
    if (!session)
        return missingEncryptionSession(d->encryptionManager, methodId);
    auto *job = sendMessageEncrypted(m, session, context);
    session->close();
    return job;
}

EncryptionJob *Client::sendMessageEncrypted(Message &m, EncryptedSession *session)
{
    return sendMessageEncrypted(m, session, {});
}

EncryptionJob *Client::sendMessageEncrypted(Message &m, EncryptedSession *session, const EncryptionContext &operation)
{
    if (!hasStream()) {
        auto *job = new EncryptionJob(d->encryptionManager);
        job->fail(EncryptionJob::Error::NetworkError, QStringLiteral("No active XMPP stream"));
        return job;
    }
    if (!session)
        return missingEncryptionSession(d->encryptionManager, {});
    if (m.id().isEmpty())
        m.setId(genUniqueId());

    const auto stanza = m.toStanza(d->stream.data());
    if (stanza.isNull()) {
        auto *job = new EncryptionJob(d->encryptionManager);
        job->fail(EncryptionJob::Error::InvalidInput, QStringLiteral("Unable to serialize message"));
        return job;
    }
    auto context = operation;
    context.requireFullContent |= m.requiresFullContentEncryption();
    m.setWasEncrypted(true);
    m.setEncryptionProtocol(session->methodId());
    return sendEncrypted(stanza.element(), session, context);
}

void Client::sendSubscription(const Jid &jid, const QString &type, const QString &nick)
{
    JT_Presence *j = new JT_Presence(rootTask());
    j->sub(jid, type, nick);
    j->go(true);
}

void Client::scheduleCapsUpdate()
{
    d->capsDirty = true;
    if (d->capsUpdatePending)
        return;
    d->capsUpdatePending = true;
    QTimer::singleShot(0, this, [this] {
        d->capsUpdatePending = false;
        if (!d->active || !d->stream || !d->presenceAdvertised
            || qobject_cast<LinkLocalService *>(d->stream.data()))
            return;
        // Coalesce publication, not the validity of already published snapshots.
        QPointer<Client> guard(this);
        if (caps() != d->announcedCaps)
            sendPresence(d->lastPresence);
        if (guard && d->presenceAdvertised)
            d->mucManager->refreshCaps();
    });
}

void Client::refreshCaps() const
{
    if (!d->capsDirty)
        return;
    d->capsDirty = false;
    d->caps = {};
    if (!d->capsman->isEnabled() || d->capsConfig.node().isEmpty())
        return;

    d->capsDisco = makeDiscoResult(d->capsConfig.node());
    d->caps = CapsSpec(d->capsDisco, d->capsConfig.hashAlgorithm().value_or(QCryptographicHash::Sha1));
    d->capsDisco.setNode(d->caps.flatten());
}

CapsSpec Client::capsForPresence(bool directed)
{
    const auto current = caps();
    // Only broadcast presence can rely on the server's caps optimization.
    const bool omit = !directed && capsOptimizationAllowed();
    if (!directed)
        d->announcedCaps = current;
    if (!current.isValid() || omit)
        return {};

    // Install the exact disco payload before handing the stanza to the stream.
    // Previously advertised nodes remain answerable throughout this session.
    d->publishedCaps.insert(current.flatten(), d->capsDisco);
    return current;
}

std::optional<DiscoItem> Client::discoForCapsNode(const QString &node) const
{
    if (node.isEmpty())
        return makeDiscoResult();
    const auto it = d->publishedCaps.constFind(node);
    if (it == d->publishedCaps.cend())
        return std::nullopt;
    return *it;
}

void Client::sendPresence(const Status &s)
{
    auto *task = new JT_Presence(rootTask());
    task->pres(s);
    if (!s.isAvailable())
        d->announcedCaps = {};
    task->go(true);
}

void Client::setPresence(const Status &s)
{
    if (auto *local = qobject_cast<LinkLocalService *>(d->stream.data())) {
        local->setStatus(s);
        ppPresence(jid(), s);
        return;
    }
    d->lastPresence = s;
    d->presenceAdvertised = d->active && d->stream && s.isAvailable() && !s.isInvisible();
    sendPresence(s);

    // PEP node+notify subscriptions are established by available presence.
    // Start XEP-0358 authority snapshots only after that stanza has been
    // queued, so live catalog events cannot normally precede the subscription.
    if (s.isAvailable())
        d->jingleManager->clientPresenceAvailable();

    ppPresence(jid(), s);
}

QString Client::OSName() const { return d->osName; }

QString Client::OSVersion() const { return d->osVersion; }

QString Client::timeZone() const { return d->tzname; }

int Client::timeZoneOffset() const { return d->tzoffset; }

/**
  \brief Returns true if Client is using old, manual time zone conversions.

  By default, conversions between UTC and local time are done automatically by Qt.
  In this mode, manualTimeZoneOffset() returns true,
  and timeZoneOffset() always retuns 0 (so you shouldn't use that function).

  However, if you call setTimeZone(), Client instance switches to old mode
  and uses given time zone offset for all calculations.
  */
bool Client::manualTimeZoneOffset() const { return d->useTzoffset; }

QString Client::clientName() const { return d->clientName; }

QString Client::clientVersion() const { return d->clientVersion; }

CapsSpec Client::caps() const
{
    refreshCaps();
    return d->caps;
}

CapsSpec Client::serverCaps() const { return d->serverCaps; }

void Client::setOSName(const QString &name)
{
    if (d->osName != name)
        scheduleCapsUpdate();
    d->osName = name;
}

void Client::setOSVersion(const QString &version)
{
    if (d->osVersion != version)
        scheduleCapsUpdate();
    d->osVersion = version;
}

void Client::setTimeZone(const QString &name, int offset)
{
    d->tzname      = name;
    d->tzoffset    = offset;
    d->useTzoffset = true;
}

void Client::setClientName(const QString &s)
{
    if (d->clientName != s)
        scheduleCapsUpdate();
    d->clientName = s;
}

void Client::setClientVersion(const QString &s)
{
    if (d->clientVersion != s)
        scheduleCapsUpdate();
    d->clientVersion = s;
}

void Client::setCaps(const CapsSpec &s)
{
    const CapsSpec config(s.node(), s.hashAlgorithm());
    if (d->capsConfig == config)
        return;
    d->capsConfig = config;
    scheduleCapsUpdate();
}

EncryptionManager *Client::encryptionManager() const { return d->encryptionManager; }

const EncryptionMetadata *Client::currentEncryptionMetadata() const { return d->currentEncryptionMetadata; }

const EncryptionMetadata *Client::currentEncryptionMetadata(const QDomElement &stanza) const
{
    return !stanza.isNull() && stanza == d->currentDecryptedStanza ? d->currentEncryptionMetadata : nullptr;
}

DiscoItem::Identity Client::identity() const { return d->identity; }

void Client::setIdentity(const DiscoItem::Identity &identity)
{
    if (!(d->identity == identity)) {
        scheduleCapsUpdate();
    }
    d->identity = identity;
}

void Client::setFeatures(const Features &f)
{
    if (!(d->features == f)) {
        scheduleCapsUpdate();
    }
    d->features = f;
}

const Features &Client::features() const { return d->features; }

DiscoItem Client::makeDiscoResult(const QString &node) const
{
    DiscoItem item;
    item.setNode(node);
    DiscoItem::Identity id = identity();
    if (id.category.isEmpty() || id.type.isEmpty()) {
        id.category = "client";
        id.type     = "pc";
    }
    item.setIdentities(id);

    Features features;

    if (d->ftman) {
        features.addFeature("http://jabber.org/protocol/bytestreams");
        features.addFeature("http://jabber.org/protocol/ibb");
        features.addFeature("http://jabber.org/protocol/si");
        features.addFeature("http://jabber.org/protocol/si/profile/file-transfer");
    }
    features.addFeature("http://jabber.org/protocol/disco#info");
    features.addFeature("jabber:x:data");
    features.addFeature("urn:xmpp:bob");
    features.addFeature("urn:xmpp:ping");
    features.addFeature("urn:xmpp:time");
    features.addFeature("urn:xmpp:message-correct:0");
    features.addFeature("urn:xmpp:extdisco:2");
    features += d->jingleManager->discoFeatures();
    features += d->encryptionManager->features();

    // TODO rather do foreach for all registered jingle apps and transports
    // TODO: since it depends on UI it needs a way to be disabled
    features.addFeature("urn:xmpp:jingle:apps:file-transfer:5");
    Hash::populateFeatures(features);
    features.addFeature(NS_CAPS);

    // Client-specific features
    features += d->features;

    item.setFeatures(features);

    // xep-0232 Software Information
    XData            si;
    XData::FieldList si_fields;

    if (!d->clientName.isEmpty()) {
        XData::Field software_field;
        software_field.setType(XData::Field::Field_TextSingle);
        software_field.setVar("software");
        software_field.setValue(QStringList(d->clientName));
        si_fields.append(software_field);
    }

    if (!d->clientVersion.isEmpty()) {
        XData::Field software_v_field;
        software_v_field.setType(XData::Field::Field_TextSingle);
        software_v_field.setVar("software_version");
        software_v_field.setValue(QStringList(d->clientVersion));
        si_fields.append(software_v_field);
    }

    if (!d->osName.isEmpty()) {
        XData::Field os_field;
        os_field.setType(XData::Field::Field_TextSingle);
        os_field.setVar("os");
        os_field.setValue(QStringList(d->osName));
        si_fields.append(os_field);
    }

    if (!d->osVersion.isEmpty()) {
        XData::Field os_v_field;
        os_v_field.setType(XData::Field::Field_TextSingle);
        os_v_field.setVar("os_version");
        os_v_field.setValue(QStringList(d->osVersion));
        si_fields.append(os_v_field);
    }
    si.setType(XData::Data_Result);
    si.setFields(si_fields);
    si.setRegistrarType("urn:xmpp:dataforms:softwareinfo");

    item.setExtensions(QList<XData>() << si);

    return item;
}

void Client::s5b_incomingReady() { handleIncoming(d->s5bman->takeIncoming()); }

void Client::ibb_incomingReady()
{
    auto c = d->ibbman->takeIncoming();
    if (!c)
        return;

    if (d->jingleIBBManager && d->jingleIBBManager->handleIncoming(c))
        return;
    handleIncoming(c);
}

void Client::handleIncoming(BSConnection *c)
{
    if (!c)
        return;
    if (!d->ftman) {
        c->close();
        c->deleteLater();
        return;
    }
    d->ftman->stream_incomingReady(c);
}

void Client::handleSMAckResponse(int h) { qDebug() << "handleSMAckResponse: h = " << h; }

//---------------------------------------------------------------------------
// LiveRosterItem
//---------------------------------------------------------------------------
LiveRosterItem::LiveRosterItem(const Jid &jid) : RosterItem(jid) { setFlagForDelete(false); }

LiveRosterItem::LiveRosterItem(const RosterItem &i)
{
    setRosterItem(i);
    setFlagForDelete(false);
}

LiveRosterItem::~LiveRosterItem() { }

void LiveRosterItem::setRosterItem(const RosterItem &i)
{
    setJid(i.jid());
    setName(i.name());
    setGroups(i.groups());
    setSubscription(i.subscription());
    setAsk(i.ask());
    setIsPush(i.isPush());
}

ResourceList &LiveRosterItem::resourceList() { return v_resourceList; }

ResourceList::Iterator LiveRosterItem::priority() { return v_resourceList.priority(); }

const ResourceList &LiveRosterItem::resourceList() const { return v_resourceList; }

ResourceList::ConstIterator LiveRosterItem::priority() const { return v_resourceList.priority(); }

bool LiveRosterItem::isAvailable() const { return v_resourceList.count() > 0; }

const Status &LiveRosterItem::lastUnavailableStatus() const { return v_lastUnavailableStatus; }

bool LiveRosterItem::flagForDelete() const { return v_flagForDelete; }

void LiveRosterItem::setLastUnavailableStatus(const Status &s) { v_lastUnavailableStatus = s; }

void LiveRosterItem::setFlagForDelete(bool b) { v_flagForDelete = b; }

//---------------------------------------------------------------------------
// LiveRoster
//---------------------------------------------------------------------------
class LiveRoster::Private {
public:
    QString groupsDelimiter;
};

LiveRoster::LiveRoster() : QList<LiveRosterItem>(), d(new LiveRoster::Private) { }
LiveRoster::LiveRoster(const LiveRoster &other) : QList<LiveRosterItem>(other), d(new LiveRoster::Private)
{
    d->groupsDelimiter = other.d->groupsDelimiter;
}

LiveRoster::~LiveRoster() { delete d; }

LiveRoster &LiveRoster::operator=(const LiveRoster &other)
{
    QList<LiveRosterItem>::operator=(other);
    d->groupsDelimiter = other.d->groupsDelimiter;
    return *this;
}
void LiveRoster::flagAllForDelete()
{
    for (Iterator it = begin(); it != end(); ++it)
        (*it).setFlagForDelete(true);
}

LiveRoster::Iterator LiveRoster::find(const Jid &j, bool compareRes)
{
    Iterator it;
    for (it = begin(); it != end(); ++it) {
        if ((*it).jid().compare(j, compareRes))
            break;
    }
    return it;
}

LiveRoster::ConstIterator LiveRoster::find(const Jid &j, bool compareRes) const
{
    ConstIterator it;
    for (it = begin(); it != end(); ++it) {
        if ((*it).jid().compare(j, compareRes))
            break;
    }
    return it;
}

void LiveRoster::setGroupsDelimiter(const QString &groupsDelimiter) { d->groupsDelimiter = groupsDelimiter; }

QString LiveRoster::groupsDelimiter() const { return d->groupsDelimiter; }

}
