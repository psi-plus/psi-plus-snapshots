/*
 * jignle-ft.h - Jingle file transfer
 * Copyright (C) 2019-2024  Sergey Ilinykh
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

#include "jingle-ft.h"
#include "jingle-jet.h"
#include "jingle-ibb.h"
#include "jingle-nstransportslist.h"
#include "jingle-session.h"

#include "xmpp_client.h"
#include "xmpp_encryption.h"
#include "xmpp_hash.h"
#include "xmpp_thumbs.h"

#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
#include <QRandomGenerator>
#endif
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QMetaObject>
#include <QMimeDatabase>
#include <QPointer>
#include <QSemaphore>
#include <QThread>
#include <QTimer>

#include <chrono>
#include <functional>

using namespace std::chrono_literals;

namespace XMPP { namespace Jingle { namespace FileTransfer {

    const QString  NS               = QStringLiteral("urn:xmpp:jingle:apps:file-transfer:5");
    constexpr auto FINALIZE_TIMEOUT = 30s;

    static const auto ConnectionFeatures = TransportFeature::Reliable | TransportFeature::Ordered
        | TransportFeature::DataOriented;

    // tags
    static const QString CHECKSUM_TAG = QStringLiteral("checksum");
    static const QString RECEIVED_TAG = QStringLiteral("received");

    class Checksum : public ContentBase {
    public:
        inline Checksum() { }
        Checksum(const QDomElement &file);
        bool        isValid() const;
        QDomElement toXml(QDomDocument *doc) const;

        File file;
    };

    class Received : public ContentBase {
    public:
        using ContentBase::ContentBase;
        QDomElement toXml(QDomDocument *doc) const;
    };

    //----------------------------------------------------------------------------
    // Checksum
    //----------------------------------------------------------------------------
    Checksum::Checksum(const QDomElement &cs) : ContentBase(cs)
    {
        file = File(cs.firstChildElement(QLatin1String("file")));
    }

    bool Checksum::isValid() const { return ContentBase::isValid() && file.isValid(); }

    QDomElement Checksum::toXml(QDomDocument *doc) const
    {
        auto el = ContentBase::toXml(doc, "checksum", NS);
        if (!el.isNull()) {
            el.appendChild(file.toXml(doc));
        }
        return el;
    }

    //----------------------------------------------------------------------------
    // Received
    //----------------------------------------------------------------------------
    QDomElement Received::toXml(QDomDocument *doc) const { return ContentBase::toXml(doc, RECEIVED_TAG, NS); }

    //----------------------------------------------------------------------------
    // ApplicationManager
    //----------------------------------------------------------------------------
    Manager::Manager(QObject *parent) : XMPP::Jingle::ApplicationManager(parent) { }

    Manager::~Manager()
    {
        if (jingleManager)
            jingleManager->unregisterApp(NS);
    }

    void Manager::setJingleManager(XMPP::Jingle::Manager *jm) { jingleManager = jm; }

    Application *Manager::startApplication(ApplicationManagerPad *pad, const QString &contentName, Origin creator,
                                           Origin senders)
    {
        if (!(contentName.size() > 0 && (senders == Origin::Initiator || senders == Origin::Responder))) {
            qDebug("Invalid Jignle FT App start parameters");
            return nullptr;
        }
        return new Application(static_cast<Pad *>(pad), contentName, creator, senders); // ContentOrigin::Remote
    }

    ApplicationManagerPad *Manager::pad(Session *session) { return new Pad(this, session); }

    void Manager::closeAll(const QString &) { }

    QStringList Manager::discoFeatures() const { return { NS }; }

    Client *Manager::client()
    {
        if (jingleManager) {
            return jingleManager->client();
        }
        return nullptr;
    }

    QStringList Manager::availableTransports() const
    {
        return jingleManager->availableTransports(ConnectionFeatures);
    }

    //----------------------------------------------------------------------------
    // Application
    //----------------------------------------------------------------------------
    class Application::Private {
    public:
        struct TransportDesc {
            Origin              creator = Origin::None;
            State               state   = State::Created;
            QPointer<Transport> transport;
        };

        Application *q = nullptr;

        Reason updateReason;
        // Action              updateToSend            = Action::NoAction;
        bool closeDeviceOnFinish       = true;
        bool streamingMode             = false;
        bool keepTransportUntilReceipt = false;
        bool receiptDeferred           = false;
        bool payloadFinished           = false;
        bool receivingPaused           = false;
        bool receiptReady              = false;
        bool receiptReleased           = false;
        // bool                endlessRange        = false; // where range in accepted file doesn't have end
        bool                               outgoingReceived       = false;
        bool                               writeLoggingStarted    = false;
        bool                               readLoggingStarted     = false;
        bool                               readingPayload         = false;
        bool                               closeObservedWhileRead = false;
        File                               file;
        File                               acceptFile; // as it comes with "accept" response
        std::optional<XMPP::Stanza::Error> lastError;
        Reason                             lastReason;
        Connection::Ptr                    connection;
        QIODevice                         *device = nullptr;
        std::optional<quint64>             bytesLeft;
        QList<Hash>                        outgoingChecksum;
        QList<Hash>                        incomingChecksum;
        QTimer                            *finalizeTimer = nullptr;
        FileHasher                        *hasher        = nullptr;
        QPointer<JET::Protection>          protection;
        bool                               nativeProtection = false;

        bool writeToConnection(const QByteArray &data)
        {
            if (connection->features() & TransportFeature::MessageOriented)
                return connection->writeDatagram(data);
            return connection->write(data) != -1;
        }

        void cancelFinalize()
        {
            if (!finalizeTimer)
                return;
            finalizeTimer->stop();
            finalizeTimer->deleteLater();
            finalizeTimer = nullptr;
        }

        void setState(State s)
        {
            QPointer<Application> guard(q);
            const auto            previous = q->_state;
            q->_state                      = s;
            if (s == State::Finished && previous != State::Finished) {
                const auto condition = lastReason.condition();
                const auto name      = file.name();
                const auto sid       = q->pad()->session()->sid();
                const auto direction = amISender() ? "send" : "receive";
                if (condition == Reason::Success || condition == Reason::Cancel) {
                    qInfo() << "Jingle file transfer ended:" << direction << "file=" << name << "sid=" << sid
                            << "reason=" << (condition == Reason::Success ? "success" : "cancel");
                } else {
                    qWarning() << "Jingle file transfer failed:" << direction << "file=" << name << "sid=" << sid
                               << "previous-state=" << int(previous) << "reason-code=" << int(condition)
                               << "reason=" << lastReason.text() << "remaining-bytes="
                               << (bytesLeft ? QString::number(*bytesLeft) : QStringLiteral("unknown"));
                }
            }
            if (s >= State::Finishing && connection)
                connection->setReadHook({});
            if (s == State::Finished)
                cancelFinalize();
            if (s == State::Finished) {
                if (device && closeDeviceOnFinish) {
                    device->close();
                    if (!guard)
                        return;
                }
                // Every terminal path releases the data connection, including
                // peer termination and failure during the checksum/receipt tail.
                if (connection) {
                    const auto closing = connection;
                    closing->close();
                    if (!guard)
                        return;
                    // Application ownership ends at its terminal state. The
                    // transport/association retains the connection until its
                    // own close/drain protocol has completed.
                    if (connection == closing)
                        connection.reset();
                }
                if (q->transport())
                    q->disconnect(q->transport().data(), &Transport::updated, q, nullptr);
            }
            if (s >= State::Finishing && q->transport()) {
                q->disconnect(q->transport().data(), &Transport::failed, q, nullptr);
                // we can still try to send transport updates
            }
            emit q->stateChanged(s);
        }

        void beginPayloadFinishing()
        {
            if (q->_state >= State::Finishing || payloadFinished)
                return;
            payloadFinished = true;
            if (keepTransportUntilReceipt) {
                if (connection)
                    connection->setReadHook({});
                return;
            }
            // A successful write only queues transport data. Keep the data
            // path alive until the peer confirms receipt; closing SCTP here
            // can reset the channel before its final packets are delivered.
            setState(State::Finishing);
        }

        void finishTransfer()
        {
            if (q->_state == State::Finished)
                return;

            // Known-size transfers retain their transport through the
            // checksum/receipt exchange. It can now drain/close safely.
            if (q->_state == State::Finishing || (payloadFinished && bytesLeft && *bytesLeft == 0)) {
                QPointer<Application> guard(q);
                const auto            closing = connection;
                if (closing) {
                    closing->close();
                    if (!guard)
                        return;
                    if (connection == closing)
                        connection.reset();
                }
                setState(State::Finished);
                return;
            }

            QPointer<Application> guard(q);
            if (device && closeDeviceOnFinish) {
                device->close();
                if (!guard)
                    return;
            }

            if (!connection) {
                setState(State::Finished);
                return;
            }

            // Legacy/unknown-size streams still use connection closure as their
            // EOF boundary, so preserve the transport-drain wait for that case.
            const auto closing       = connection;
            const auto weak          = closing.toWeakRef();
            auto       completeClose = [this, weak]() {
                if (q->_state != State::Finishing)
                    return;
                const auto closed = weak.lock();
                if (closed && connection == closed)
                    connection.reset();
                setState(State::Finished);
            };

            q->connect(closing.data(), &ByteStream::connectionClosed, q, completeClose);
            q->connect(closing.data(), &ByteStream::delayedCloseFinished, q, completeClose);

            setState(State::Finishing);
            if (!guard)
                return;
            closing->close();
            if (!guard)
                return;

            if (q->_state == State::Finishing && !closing->isOpen())
                QTimer::singleShot(0, q, completeClose);
        }

        void onReceived()
        {
            if (!amISender() || q->_state == State::Finished || q->_terminationReason.isValid())
                return;
            lastReason = Reason(Reason::Condition::Success);
            finishTransfer();
        }

        void onIncomingChecksum(const QList<Hash> &hashes)
        {
            if (q->_state == State::Finished || q->_terminationReason.isValid())
                return;
            if (!hasher || q->_senders != q->_pad->session()->peerRole()) {
                qDebug("jignle-ft: unexpected incoming checksum. was it negotiated? %s",
                       qUtf8Printable(q->pad()->session()->peer().full()));
                return;
            }
            incomingChecksum = hashes;
            tryFinalizeIncoming();
        }

        void handleStreamFail(const QString &errorMsg = {})
        {
            lastReason = Reason(Reason::Condition::FailedApplication,
                                errorMsg.isEmpty() ? QString::fromLatin1("stream failed") : errorMsg);
            if (connection)
                connection->setReadHook({});
            q->remove(lastReason.condition(), lastReason.text());
        }

        void expectReceived()
        {
            qDebug("jingle-ft: waiting for <received> for %s", qUtf8Printable(q->pad()->session()->peer().full()));
            expectFinalize([this]() { handleStreamFail(QStringLiteral("timed out waiting for file receipt")); });
        }

        void expectFinalize(std::function<void()> &&timeoutCallback)
        {
            if (finalizeTimer || q->state() == State::Finished)
                return;
            finalizeTimer = new QTimer(q);
            finalizeTimer->setSingleShot(true);
            finalizeTimer->setInterval(FINALIZE_TIMEOUT);
            q->connect(finalizeTimer, &QTimer::timeout, q, timeoutCallback);
            finalizeTimer->start();
        }

        void setDevice(QIODevice *dev, bool closeOnFinish)
        {
            device              = dev;
            closeDeviceOnFinish = closeOnFinish;
            if (file.hash().isValid() && file.hash().data().isEmpty() && file.range().hashes.isEmpty()) {
                // no precomputated hashes
                hasher = new FileHasher(file.hash().type());
            }
            if (q->senders() == q->pad()->session()->role()) {
                writeNextBlockToTransport();
            } else {
                readNextBlockFromTransport();
            }
        }

        inline std::size_t getBlockSize()
        {
            auto sz = connection->blockSize();
            return sz ? sz : 8192;
        }

        void writeNextBlockToTransport()
        {
            if (q->_state >= State::Finishing || payloadFinished || !connection)
                return;

            if (bytesLeft && *bytesLeft == 0) {
                QPointer<Application> guard(q);
                beginPayloadFinishing();
                if (!guard)
                    return;
                if (hasher) {
                    auto hash = hasher->result();
                    if (hash.isValid()) {
                        outgoingChecksum << hash;
                        emit q->updated();
                        return;
                    }
                }
                expectReceived();
                return; // everything is written
            }
            quint64 sz = getBlockSize();
            if (bytesLeft && sz > *bytesLeft) {
                sz = *bytesLeft;
            }
            QByteArray data;
            if (device->isSequential()) {
                sz = qMin(sz, quint64(device->bytesAvailable()));
                if (!sz)
                    return; // we will come back on readyRead
            }
            data.resize(sz);
            QPointer<Application> guard(q);
            auto                  readSz = device->read(data.data(), sz);
            if (!guard)
                return;
            if (readSz < 0) {
                handleStreamFail(QString::fromLatin1("source device failed"));
                return;
            }
            data.resize(readSz);
            if (readSz == 0) {
                if (!bytesLeft) {
                    lastReason = Reason(Reason::Condition::Success);
                    if (hasher) {
                        auto hash = hasher->result();
                        if (hash.isValid()) {
                            outgoingChecksum << hash;
                            emit q->updated();
                            return;
                        }
                    }
                    finishTransfer();
                } else {
                    handleStreamFail();
                }
                return;
            } else if (hasher) {
                hasher->addData(data);
            }

            const bool written = writeToConnection(data);
            if (!guard)
                return;
            if (!written) {
                handleStreamFail();
                return;
            }

            // Account bytes before notifying user code. progress() is reentrant
            // and may delete the application.
            if (bytesLeft)
                *bytesLeft -= data.size();
            emit q->progress(device->pos());
            if (guard && connection && !connection->bytesToWrite()) {
                // A buffering connection can accept a short write without
                // emitting bytesWritten. Feed more input on the next turn
                // rather than waiting for a transport notification.
                QMetaObject::invokeMethod(q, [this]() {
                    if (connection && !connection->bytesToWrite())
                        writeNextBlockToTransport();
                }, Qt::QueuedConnection);
            }
        }

        void readNextBlockFromTransport()
        {
            if (receivingPaused || payloadFinished || q->_state >= State::Finishing || !connection)
                return;
            quint64 bytesAvail;
            while ((!bytesLeft || *bytesLeft > 0)
                   && ((bytesAvail = connection->bytesAvailable()) || (connection->hasPendingDatagrams()))) {
                QByteArray            data;
                QPointer<Application> guard(q);
                readingPayload = true;
                if (connection->features() & TransportFeature::MessageOriented) {
                    data = connection->readDatagram().data();
                } else {
                    quint64 sz = 65536; // shall we respect transport->blockSize() ?
                    if (bytesLeft && sz > *bytesLeft) {
                        sz = *bytesLeft;
                    }
                    if (sz > bytesAvail) {
                        sz = bytesAvail;
                    }
                    data = connection->read(sz);
                }
                if (!guard)
                    return;
                readingPayload = false;

                // qDebug("JINGLE-FT read %d bytes from connection", data.size());
                if (data.isEmpty()) {
                    handleStreamFail();
                    return;
                }
                if (hasher) {
                    hasher->addData(data);
                }
                if (!data.isEmpty() && device->write(data) == -1) {
                    if (!guard)
                        return;
                    handleStreamFail();
                    return;
                }
                if (!guard)
                    return;

                // The returned payload becomes application-visible before any
                // close observed during read() is interpreted.
                if (bytesLeft)
                    *bytesLeft -= data.size();

                const bool deferredClose = closeObservedWhileRead;
                closeObservedWhileRead   = false;
                if (deferredClose) {
                    tryFinalizeIncoming();
                    if (!guard || q->_state >= State::Finishing)
                        return;
                }

                emit q->progress(device->pos());
                if (!guard || receivingPaused)
                    return;
            }
            if (bytesLeft && *bytesLeft == 0) {
                QPointer<Application> guard(q);
                if (protection && !protection->authenticated()) {
                    // In particular, an empty file has no plaintext bytes
                    // to read while its final authentication tag is in flight.
                    return;
                }
                beginPayloadFinishing();
                if (guard)
                    tryFinalizeIncoming();
            }
        }

        bool amISender() const { return q->senders() == q->pad()->session()->role(); }
        bool amIReceiver() const { return q->senders() != q->pad()->session()->role(); }

        void onConnectionEnded()
        {
            if (payloadFinished || q->_state >= State::Finishing)
                return;
            if (amIReceiver()) {
                if (readingPayload) {
                    closeObservedWhileRead = true;
                    return;
                }
                tryFinalizeIncoming();
            } else {
                // The receiver may close after the final payload but before
                // our queued bytesWritten callback advances the sender. Keep
                // waiting for receipt; closure alone does not prove success.
                if (bytesLeft && *bytesLeft == 0)
                    writeNextBlockToTransport();
                else
                    handleStreamFail(QString::fromLatin1("connection closed before transfer completion"));
            }
        }

        void onConnectionConnected(Connection::Ptr newConnection)
        {
            qDebug("jingle-ft: connected. ready to transfer user data with %s",
                   qUtf8Printable(q->pad()->session()->peer().full()));
            connection = newConnection;

            lastReason = {};
            lastError  = {};

            const auto range = acceptFile.range();
            const auto size  = acceptFile.size() ? acceptFile.size() : file.size();
            bytesLeft.reset();
            if (range.isValid()) {
                if (size && (range.offset > *size || range.length > *size - range.offset)) {
                    handleStreamFail(QStringLiteral("invalid file range"));
                    return;
                }
                if (range.length)
                    bytesLeft = range.length;
                else if (size)
                    bytesLeft = *size - range.offset;
            } else {
                bytesLeft = size;
            }

            if (protection && protection->encrypted()) {
                // The connection wrapper owns the cipher and authentication tag.
                // FileTransfer deals exclusively in plaintext bytes.
                if (!bytesLeft) {
                    handleStreamFail(QStringLiteral("this transfer cannot be end-to-end encrypted"));
                    return;
                }
                connection = protection->wrap(std::move(newConnection), amISender(), *bytesLeft);
                if (!connection) {
                    handleStreamFail(QStringLiteral("could not initialize the encrypted connection"));
                    return;
                }
            }

            if (streamingMode) {
                qDebug("jingle-ft: streaming mode is active for %s",
                       qUtf8Printable(q->pad()->session()->peer().full()));
                if (amIReceiver()) {
                    connection->setReadHook([this](char *buf, qint64 size) {
                        // in streaming mode we need this to compute hash sum and detect stream end is size was defined
                        if (hasher) {
                            hasher->addData(QByteArray::fromRawData(buf, size));
                        }
                        if (bytesLeft) {
                            *bytesLeft -= quint64(size);
                        }
                        if (bytesLeft && *bytesLeft == 0 && (!protection || protection->authenticated()))
                            tryFinalizeIncoming();
                    });
                    // An empty authenticated range (or a separately arriving
                    // tag) may complete without another plaintext read.
                    q->connect(connection.data(), &Connection::readyRead, q, [this]() {
                        if (bytesLeft && *bytesLeft == 0 && (!protection || protection->authenticated()))
                            tryFinalizeIncoming();
                    });
                    q->connect(connection.data(), &ByteStream::connectionClosed, q, [this]() { onConnectionEnded(); });
                }
                QPointer<Application> guard(q);
                setState(State::Active);
                if (guard)
                    emit q->connectionReady();
                if (guard && amIReceiver() && bytesLeft && *bytesLeft == 0
                    && (!protection || protection->authenticated()))
                    tryFinalizeIncoming();
                return;
            }

            connect(connection.data(), &Connection::readyRead, q, [this]() {
                if (q->transport() && q->transport()->pad())
                    q->transport()->pad()->noteIncomingActivity();
                if (!readLoggingStarted) {
                    qDebug("jingle-ft: got first readRead for %s", qUtf8Printable(q->pad()->session()->peer().full()));
                    readLoggingStarted = true;
                }
                if (!device) {
                    return;
                }
                if (q->pad()->session()->role() != q->senders()) {
                    readNextBlockFromTransport();
                }
            });
            connect(
                connection.data(), &Connection::bytesWritten, q,
                [this](qint64 bytes) {
                    if (!writeLoggingStarted) {
                        qDebug("jingle-ft: wrote first %lld bytes for %s.", bytes,
                               qUtf8Printable(q->pad()->session()->peer().full()));
                        writeLoggingStarted = true;
                    }
                    if (q->_state >= State::Finishing || !connection)
                        return;
                    auto bs = getBlockSize();
                    if (q->pad()->session()->role() == q->senders() && quint64(connection->bytesToWrite()) < bs)
                        writeNextBlockToTransport();
                },
                Qt::QueuedConnection);

            connect(connection.data(), &ByteStream::connectionClosed, q, [this]() { onConnectionEnded(); });
            if (amIReceiver())
                connect(connection.data(), &Connection::disconnected, q, [this]() { onConnectionEnded(); });

            QPointer<Application> guard(q);
            setState(State::Active);
            if (!guard)
                return;
            if (acceptFile.range().isValid()) {
                emit q->deviceRequested(acceptFile.range().offset, bytesLeft);
            } else {
                emit q->deviceRequested(0, bytesLeft);
            }
        }

        void tryFinalizeIncoming()
        {
            const bool moreBytesExpected = bytesLeft && *bytesLeft > 0;
            if (protection && protection->encrypted() && !protection->authenticated()) {
                // A checksum IQ may arrive before the transport is connected.
                // Wait for its authentication tag instead of treating this as EOF.
                if (!connection || connection->isOpen())
                    return;
                handleStreamFail(QStringLiteral("JET stream ended without authentication"));
                return;
            }
            if (q->_state == State::Finished || receiptReady || outgoingReceived || q->_terminationReason.isValid())
                return;
            if (bytesLeft && !moreBytesExpected && q->_state < State::Finishing) {
                QPointer<Application> guard(q);
                beginPayloadFinishing();
                if (!guard)
                    return;
            }
            if (moreBytesExpected) {
                if (connection && connection->isOpen())
                    return;
                handleStreamFail(QString::fromLatin1("connection closed before expected file size was received"));
                return;
            }

            // data read finished. check other stuff
            if (hasher && incomingChecksum.isEmpty()) {
                qDebug("jignle-ft: waiting for <checksum> with %s", qUtf8Printable(q->pad()->session()->peer().full()));
                expectFinalize(
                    [this]() { handleStreamFail(QStringLiteral("timed out waiting for negotiated file checksum")); });
                return;
            }
            if (hasher) {
                auto expectedHash = hasher->result();
                bool found        = false;
                for (auto const &h : std::as_const(incomingChecksum)) {
                    if (h.type() != expectedHash.type())
                        continue;
                    if (h == expectedHash) {
                        qDebug("hurray! checksum matched!");
                        lastReason = Reason(Reason::Condition::Success);
                    } else {
                        qDebug("failure! checksum mismatch! expected %s != %s", qPrintable(expectedHash.toString()),
                               qPrintable(h.toString()));
                        q->remove(Reason::Condition::MediaError, "checksum mismatch");
                        return;
                    }
                    found = true;
                    break;
                }
                if (!found) {
                    handleStreamFail(QStringLiteral("negotiated file checksum algorithm is missing"));
                    return;
                }
            }
            cancelFinalize();
            receiptReady = true;
            QPointer<Application> guard(q);
            emit                  q->payloadVerified();
            if (!guard || q->_terminationReason.isValid() || q->_state == State::Finished)
                return;
            if (receiptDeferred) {
                if (!outgoingReceived)
                    expectFinalize([this]() { handleStreamFail(QStringLiteral("deferred file receipt timed out")); });
                return;
            }
            receiptReleased  = true;
            outgoingReceived = true;
            emit q->updated();
        }

        void prepareThumbnail(File &file)
        {
            if (file.thumbnail().data.size()) {
                auto    client = q->pad()->session()->manager()->client();
                auto    thumb  = file.thumbnail();
                auto    bm     = client->bobManager();
                BoBData data   = bm->append(thumb.data, thumb.mimeType);
                thumb.uri      = QLatin1String("cid:") + data.cid();
                file.setThumbnail(thumb);
            }
        }
    };

    Application::Application(Pad *pad, const QString &contentName, Origin creator, Origin senders) : d(new Private)
    {
        d->q = this;
        setParent(pad);
        _pad          = pad;
        _contentName  = contentName;
        _creator      = creator;
        _senders      = senders;
        d->protection = pad->session()->manager()->jet()->pad(pad->session())->createProtection(this, contentName);
        connect(d->protection, &JET::Protection::failed, this, [this](const QString &error) {
            if (_state < State::Finishing)
                remove(Reason::SecurityError, error);
        });
        auto *session = pad->session();
        _transportSelector = std::make_unique<ProfileTransportSelector>(
            session, session->manager()->availableTransportProfiles(ConnectionFeatures));
    }

    Application::~Application()
    {
        setParent(nullptr);
        if (d->connection)
            d->connection->setReadHook({});
        delete d->hasher;
        qDebug("jingle-ft: destroyed for %s", qUtf8Printable(pad()->session()->peer().full()));
    }

    void Application::setState(State state) { d->setState(state); }

    const std::optional<Stanza::Error> &Application::lastError() const { return d->lastError; }

    Reason Application::lastReason() const { return d->lastReason; }

    static Application::SetDescError parseDescription(const QDomElement &description, File &file)
    {
        auto el = description.firstChildElement("file");
        if (el.isNull())
            return Application::Unparsed;

        auto f = File(el);
        if (!f.isValid())
            return Application::IncompatibleParameters;

        file = f;
        return Application::Ok;
    }

    Application::SetDescError Application::setRemoteOffer(const QDomElement &description)
    {
        File f;
        auto ret = parseDescription(description, f);
        if (ret == Application::Ok)
            d->file = f;
        return ret;
    }

    bool Application::setRemoteContentExtensions(const QDomElement &content)
    {
        return d->protection->setIncomingContent(content);
    }

    Application::SetDescError Application::setRemoteAnswer(const QDomElement &description)
    {
        File f;
        auto ret = parseDescription(description, f);
        if (ret == Application::Ok) {
            d->acceptFile = f;
            setState(State::Accepted);
        }
        return ret;
    }

    QDomElement Application::makeLocalOffer()
    {
        if (!d->file.isValid()) {
            return QDomElement();
        }
        auto doc = _pad->doc();
        auto el  = doc->createElementNS(NS, "description");

        d->prepareThumbnail(d->file);
        el.appendChild(d->file.toXml(doc));
        return el;
    }

    QDomElement Application::makeLocalAnswer()
    {
        if (!d->file.isValid()) {
            return QDomElement();
        }
        if (!d->acceptFile.isValid()) {
            d->acceptFile = d->file;
        }
        auto doc = _pad->doc();
        auto el  = doc->createElementNS(NS, "description");
        el.appendChild(d->acceptFile.toXml(doc));
        return el;
    }

    void Application::setFile(const File &file) { d->file = file; }

    void Application::setFile(const QFileInfo &fi, const QString &description, const Thumbnail &thumb)
    {
        QMimeDatabase mimeDb;

        auto hash = Hash::fastestHash(pad()->session()->peerFeatures());
        if (hash.isValid() && fi.size() < 10e6) { // compute hash dynamically (in a thread) for large files
            QFile f(fi.absoluteFilePath());
            if (f.open(QIODevice::ReadOnly)) {
                hash.compute(&f);
                f.close();
            } else {
                qWarning("failed to open %s: %s", qPrintable(fi.absoluteFilePath()), qPrintable(f.errorString()));
            }
        }

        File file;
        file.setDate(fi.lastModified());
        file.setDescription(description);
        file.addHash(hash);
        file.setMediaType(mimeDb.mimeTypeForFile(fi).name());
        file.setName(fi.fileName());
        file.setRange(); // indicate range support
        file.setSize(quint64(fi.size()));
        file.setThumbnail(thumb);
        d->file = file;
    }

    File Application::file() const { return d->file; }

    File Application::acceptFile() const { return d->acceptFile; }

    void Application::setAcceptFile(const File &file) const { d->acceptFile = file; }

    bool Application::isTransportReplaceEnabled() const { return _state < State::Active; }

    bool Application::canShareTransport(const Transport *transport) const
    {
        if (XMPP::Jingle::Application::canShareTransport(transport))
            return true;
        if (!transport || d->nativeProtection)
            return false;
        // A content using JET can share an association which does not itself
        // authenticate the peer. Do not upgrade or restart that association.
        return d->protection->encrypted() || d->protection->hasIncomingSecurity()
            || (isLocal() && pad()->session()->manager()->jet()->pad(pad()->session())->canPrepareOutgoing());
    }

    void Application::prepareTransport()
    {
        // JET security is negotiated on the content, not transport-replace.
        // Do not replace native encryption with a plaintext transport. A
        // replacement that needs JET must negotiate a fresh file content.
        if (d->nativeProtection && (!_transport || !_transport->requireAuthenticatedEncryption())) {
            remove(Reason::SecurityError, QStringLiteral("Replacement transport cannot authenticate the peer"));
            return;
        }
        if (!_transport
            || !_transport->setEncryptionPolicy(d->nativeProtection ? EncryptionPolicy::Required
                                                                    : EncryptionPolicy::Disabled)) {
            remove(Reason::SecurityError, QStringLiteral("Transport protection policy is incompatible"));
            return;
        }
        QPointer<Application> guard(this);
        const auto            expected = _transport;
        expectSingleConnection(ConnectionFeatures,
                               [this](Connection::Ptr connection) { d->onConnectionConnected(connection); });
        if (guard && expected && _transport == expected && _state < State::Finishing)
            expected->prepare();
    }

    void Application::setStreamingMode(bool mode)
    {
        Q_ASSERT(_senders != _pad->session()->role());
        if (_senders == _pad->session()->role()) {
            qCritical("streaming mode is implemented only for receiving, not sending");
            remove(Reason::GeneralError, "unsupported file sender streaming mode");
            return;
        }
        if (_state <= State::Connecting) {
            d->streamingMode = mode;
        }
    }

    void Application::setKeepTransportUntilReceipt(bool enabled)
    {
        if (_state <= State::Connecting)
            d->keepTransportUntilReceipt = enabled;
    }

    void Application::setReceiptDeferred(bool enabled)
    {
        if (_state <= State::Connecting)
            d->receiptDeferred = enabled;
    }

    void Application::setReceivingPaused(bool paused)
    {
        if (!d->amIReceiver() || d->receivingPaused == paused)
            return;
        d->receivingPaused = paused;
        if (!paused)
            QTimer::singleShot(0, this, [this]() {
                if (d->device && !d->streamingMode)
                    d->readNextBlockFromTransport();
            });
    }

    bool Application::acknowledgeReceived()
    {
        if (!d->amIReceiver() || !d->receiptReady || d->receiptReleased || _state == State::Finished
            || _terminationReason.isValid())
            return false;
        d->cancelFinalize();
        d->receiptReleased  = true;
        d->outgoingReceived = true;
        emit updated();
        return true;
    }

    XMPP::Jingle::Application::Update Application::evaluateOutgoingUpdate()
    {
        if (_terminationReason.isValid())
            return XMPP::Jingle::Application::evaluateOutgoingUpdate();
        if (!isValid()) {
            _update = { Action::NoAction, Reason() };
            return _update;
        }

        if ((_state == State::Active || _state == State::Finishing)
            && (d->outgoingChecksum.size() > 0 || d->outgoingReceived))
            _update = { Action::SessionInfo, Reason() };
        else
            return XMPP::Jingle::Application::evaluateOutgoingUpdate();
        return _update;
    }

    OutgoingUpdate Application::takeOutgoingUpdate()
    {
        qDebug("jingle-ft: take outgoing update for %s", qUtf8Printable(pad()->session()->peer().full()));
        if (_update.action == Action::NoAction) {
            return OutgoingUpdate();
        }

        auto client = _pad->session()->manager()->client();
        auto doc    = client->doc();

        if (_update.action == Action::SessionInfo && (d->outgoingChecksum.size() > 0 || d->outgoingReceived)) {
            if (d->outgoingReceived) {
                d->outgoingReceived = false;
                Received received(creator(), _contentName);
                return OutgoingUpdate { QList<QDomElement>() << received.toXml(doc), [this](bool) {
                                           d->lastReason = Reason(Reason::Condition::Success);
                                           d->finishTransfer();
                                       } };
            }
            if (!d->outgoingChecksum.isEmpty()) {
                ContentBase cb(creator(), _contentName);
                File        f;
                if (d->acceptFile.range().isValid()) {
                    Range r  = d->acceptFile.range();
                    r.hashes = d->outgoingChecksum;
                    f.setRange(r);
                } else {
                    f.setHashes(d->outgoingChecksum);
                }
                auto el = cb.toXml(doc, "checksum", NS);
                el.appendChild(f.toXml(doc));
                d->outgoingChecksum.clear();
                return OutgoingUpdate { QList<QDomElement>() << el, [this](bool) { d->expectReceived(); } };
            }
        }
        const bool outgoingOffer = _update.action == Action::ContentAdd && _creator == _pad->session()->role();
        auto       result        = XMPP::Jingle::Application::takeOutgoingUpdate();
        if (outgoingOffer && !std::get<0>(result).isEmpty()) {
            auto security = d->protection->outgoingSecurity(doc);
            if (!security.isNull())
                std::get<0>(result).first().appendChild(security);
        }
        return result;
    }

    void Application::prepare()
    {
        if (_state >= State::Finishing || _terminationReason.isValid())
            return;
        // A ranged download can target an explicit source without verified
        // caps. Only IBB can be offered without assuming DTLS/SCTP support.
        if (!_transport && isLocal() && d->streamingMode && _pad->session()->peerFeatures().isEmpty()) {
            auto ibb = _pad->session()->newOutgoingTransport(IBB::NS);
            if (ibb && !setTransport(ibb))
                ibb->releaseIfUnused();
        }
        if (!_transport)
            selectNextTransport();
        if (!_transport)
            return;
        lockEncryptionPolicy();

        if (!d->protection->hasIncomingSecurity() && !d->protection->prepared()
            && (isRemote() || encryptionPolicy() != EncryptionPolicy::Disabled)
            && _transport->supportsAuthenticatedEncryption())
            d->nativeProtection = _transport->requireAuthenticatedEncryption();
        QPointer<Application> guard(this);
        d->protection->prepare(
            creator() == pad()->session()->role(), encryptionPolicy(),
            [guard](const QString &error) {
                if (!guard || guard->_state >= State::Finishing)
                    return;
                if (!error.isEmpty()) {
                    guard->remove(Reason::SecurityError, error);
                    return;
                }
                guard->d->setState(State::ApprovedToSend);
                if (guard)
                    guard->prepareTransport();
            },
            d->nativeProtection);
    }

    void Application::start()
    {
        if (_transport) {
            d->setState(State::Connecting);
            _transport->start();
        }
        // TODO we need QIODevice somewhere here
    }

    void Application::remove(Reason::Condition cond, const QString &comment)
    {
        if (_state == State::Finished)
            return;
        // Finishing is a successful payload/signaling tail, not an immunity to
        // integrity or transport failure. Success cannot re-enter an existing
        // finishing tail, but a fatal reason must remain able to terminate it.
        if (_state == State::Finishing && cond == Reason::Condition::Success)
            return;

        _terminationReason = Reason(cond, comment);
        d->lastReason      = _terminationReason;
        d->cancelFinalize();

        QPointer<Application> guard(this);
        if (d->connection)
            d->connection->setReadHook({});
        if (_transport) {
            _transport->disconnect(this);
            _transport->stop();
            if (!guard)
                return;
        }

        if (_creator == _pad->session()->role() && _state <= State::ApprovedToSend) {
            // local content, not yet sent to remote
            setState(State::Finished);
            return;
        }

        emit updated();
    }

    void Application::incomingRemove(const Reason &r)
    {
        // Session success is an alternative to <received/> (XEP-0234 6.6).
        // It cannot erase a local integrity/stream failure or complete a
        // known-size transfer whose advertised payload is still outstanding.
        if (_terminationReason.isValid())
            d->lastReason = _terminationReason;
        else if (r.condition() == Reason::Success && d->amIReceiver() && !d->receiptReady && d->protection
                 && d->protection->encrypted() && !d->protection->authenticated())
            d->lastReason = Reason(Reason::SecurityError, QStringLiteral("session ended before JET authentication"));
        else if (r.condition() == Reason::Success && d->bytesLeft && *d->bytesLeft != 0)
            d->lastReason = Reason(Reason::FailedApplication, QStringLiteral("session ended before file completion"));
        else
            d->lastReason = r;
        d->setState(State::Finished);
    }

    bool Application::isValid() const
    {
        return d->file.isValid() && _contentName.size() > 0
            && (_senders == Origin::Initiator || _senders == Origin::Responder);
    }

    bool Application::isTransportEncrypted() const { return d->protection->encrypted(); }

    void Application::setDevice(QIODevice *dev, bool closeOnFinish)
    {
        if (!dev) { // failed to provide proper device
            _terminationReason
                = Reason(Reason::Condition::FailedApplication, QString::fromLatin1("No destination device"));
            emit updated();
            return;
        }
        d->setDevice(dev, closeOnFinish);
    }

    Connection::Ptr Application::connection() const { return d->connection.staticCast<XMPP::Jingle::Connection>(); }

    Pad::Pad(Manager *manager, Session *session) : ApplicationManagerPad(session), _manager(manager), _session(session)
    {
    }

    QDomElement Pad::takeOutgoingSessionInfoUpdate()
    {
        return QDomElement(); // TODO
    }

    Pad::~Pad()
    {
        setParent(nullptr);
        destroyOwnedObjects();
    }

    QString Pad::ns() const { return NS; }

    Session *Pad::session() const { return _session; }

    ApplicationManager *Pad::manager() const { return _manager; }

    QString Pad::generateContentName(Origin senders)
    {
        QString prefix = senders == _session->role() ? "fileoffer" : "filereq";
        QString name;
        do {
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
            name = prefix + QString("_%1").arg(QRandomGenerator::global()->generate() & 0xffff, 4, 16, QChar('0'));
#else
            name = prefix + QString("_%1").arg(qrand() & 0xffff, 4, 16, QChar('0'));
#endif
        } while (_session->content(name, _session->role()));
        return name;
    }

    bool Pad::incomingSessionInfo(const QDomElement &jingle)
    {
        for (auto el = jingle.firstChildElement(); !el.isNull(); el = el.nextSiblingElement()) {
            if (el.tagName() == CHECKSUM_TAG) {
                Checksum checksum(el);
                auto     app = session()->content(checksum.name, checksum.creator);
                if (app) {
                    qDebug("jignle-ft: got checksum: %s for %s", qPrintable(checksum.file.hashes().value(0).toString()),
                           qUtf8Printable(session()->peer().full()));
                    auto      *transfer = static_cast<Application *>(app);
                    const auto range    = checksum.file.range();
                    if (range.isValid()) {
                        const auto expected = transfer->acceptFile().range();
                        if (!expected.isValid() || range.offset != expected.offset || range.length != expected.length) {
                            transfer->remove(Reason::MediaError, QStringLiteral("checksum describes another range"));
                            return true;
                        }
                        const QPointer<Application> guard(transfer);
                        emit                        transfer->remoteChecksumReceived(checksum.file);
                        if (!guard || transfer->state() == State::Finished)
                            return true;
                        transfer->d->onIncomingChecksum(range.hashes);
                    } else {
                        const QPointer<Application> guard(transfer);
                        emit                        transfer->remoteChecksumReceived(checksum.file);
                        if (!guard || transfer->state() == State::Finished)
                            return true;
                        transfer->d->onIncomingChecksum(checksum.file.hashes());
                    }
                }
                return true;
            } else if (el.tagName() == RECEIVED_TAG) {
                Received received(el);
                auto     app = session()->content(received.name, received.creator);
                if (app) {
                    qDebug("jingle-ft: got received for %s", qUtf8Printable(session()->peer().full()));
                    static_cast<Application *>(app)->d->onReceived();
                }
                return true;
            } else {
                // TODO report actual error
                qDebug("jingle-ft: unknown session-info: %s", qPrintable(el.tagName()));
            }
        }
        return false;
    }

    void Pad::addOutgoingOffer(const File &file)
    {
        auto selfp = _session->applicationPad(NS);
        auto app   = _manager->startApplication(selfp, "ft", _session->role(), _session->role());
        app->setFile(file);
    }

} // namespace FileTransfer
} // namespace Jingle
} // namespace XMPP
