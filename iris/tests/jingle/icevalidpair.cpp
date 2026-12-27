// SPDX-License-Identifier: LGPL-2.1-or-later

#include "../../src/irisnet/noncore/stunmessage.h"
#include <iris/ice176.h>

#include <QCoreApplication>
#include <QDebug>
#include <QEventLoop>
#include <QNetworkDatagram>
#include <QTimer>
#include <QUdpSocket>
#include <QtCrypto>

using namespace XMPP;

static void check(bool ok, const char *message)
{
    if (!ok)
        qFatal("%s", message);
}

static void runPair(bool usingProtocolSignalsIce2, bool omitRemoteCandidatesOnInitiator = false,
                    bool unfinishedStunDiscovery = false)
{
    Ice176 first;
    Ice176 second;
    // Keep a STUN endpoint silent on purpose: final ICE nomination must end
    // trickle gathering even while a discovery transaction is still pending.
    QUdpSocket silentStun;
    if (unfinishedStunDiscovery) {
        check(silentStun.bind(QHostAddress(QHostAddress::LocalHost), 0), "Cannot bind silent STUN endpoint");
        first.setStunBindService(QHostAddress::LocalHost, silentStun.localPort());
    }
    int firstActivity  = 0;
    int secondActivity = 0;
    QObject::connect(&first, &Ice176::peerActivity, [&] { ++firstActivity; });
    QObject::connect(&second, &Ice176::peerActivity, [&] { ++secondActivity; });

    const QList<Ice176::LocalAddress> localAddresses { Ice176::LocalAddress { QHostAddress::LocalHost } };
    for (auto *ice : { &first, &second }) {
        ice->setLocalAddresses(localAddresses);
        ice->setComponentCount(1);
        Ice176::Features features = Ice176::Trickle;
        if (usingProtocolSignalsIce2)
            features |= Ice176::NotNominatedData;
        ice->setLocalFeatures(features);
    }

    QList<Ice176::Candidate> firstCandidates;
    QList<Ice176::Candidate> secondCandidates;
    bool                     firstStarted  = false;
    bool                     secondStarted = false;

    QObject::connect(&first, &Ice176::localCandidatesReady,
                     [&](const QList<Ice176::Candidate> &candidates) { firstCandidates += candidates; });
    QObject::connect(&second, &Ice176::localCandidatesReady,
                     [&](const QList<Ice176::Candidate> &candidates) { secondCandidates += candidates; });
    QObject::connect(&first, &Ice176::started, [&]() { firstStarted = true; });
    QObject::connect(&second, &Ice176::started, [&]() { secondStarted = true; });

    first.start(Ice176::Initiator);
    second.start(Ice176::Responder);

    QEventLoop gatherLoop;
    QTimer     gatherPoll;
    QTimer     gatherDeadline;
    gatherDeadline.setSingleShot(true);
    QObject::connect(&gatherDeadline, &QTimer::timeout, &gatherLoop, &QEventLoop::quit);
    QObject::connect(&gatherPoll, &QTimer::timeout, &gatherLoop, [&]() {
        if (firstStarted && secondStarted && !firstCandidates.isEmpty() && !secondCandidates.isEmpty())
            gatherLoop.quit();
    });
    gatherPoll.start(5);
    gatherDeadline.start(3000);
    gatherLoop.exec();
    gatherPoll.stop();

    check(firstStarted && secondStarted, "ICE agents did not start");
    check(!firstCandidates.isEmpty() && !secondCandidates.isEmpty(), "ICE agents did not gather host candidates");

    first.setRemoteCredentials(second.localUfrag(), second.localPassword());
    second.setRemoteCredentials(first.localUfrag(), first.localPassword());
    // Exercise peer-reflexive discovery: only the responder learns candidates
    // through trickle, while the initiator initially has credentials alone.
    if (!omitRemoteCandidatesOnInitiator)
        first.addRemoteCandidates(secondCandidates);
    second.addRemoteCandidates(firstCandidates);

    bool firstSelected              = false;
    bool secondSelected             = false;
    int  firstGatherCompletions     = 0;
    bool firstGatherBeforeSelection = false;
    QObject::connect(&first, &Ice176::localGatheringComplete, [&]() {
        ++firstGatherCompletions;
        firstGatherBeforeSelection = !firstSelected;
    });
    bool firstReady                 = false;
    bool secondReady                = false;
    bool firstReadyBeforeSelection  = false;
    bool secondReadyBeforeSelection = false;
    bool earlySent                  = false;
    bool earlyReceived              = false;
    bool selectedSent               = false;
    bool selectedReceived           = false;

    const QByteArray early = QByteArrayLiteral("valid-pair-before-nomination");
    const QByteArray final = QByteArrayLiteral("selected-pair-after-nomination");

    QObject::connect(&first, &Ice176::componentReady, [&](int component) {
        check(component == 0, "unexpected first ICE component");
        firstSelected = true;
    });
    QObject::connect(&second, &Ice176::componentReady, [&](int component) {
        check(component == 0, "unexpected second ICE component");
        secondSelected = true;
    });

    QObject::connect(&first, &Ice176::readyToSendMedia, [&]() {
        firstReady                = true;
        firstReadyBeforeSelection = !firstSelected;
        if (usingProtocolSignalsIce2) {
            earlySent = true;
            first.writeDatagram(0, early);
        }
    });
    QObject::connect(&second, &Ice176::readyToSendMedia, [&]() {
        secondReady                = true;
        secondReadyBeforeSelection = !secondSelected;
    });

    QObject::connect(&second, &Ice176::readyRead, [&](int component) {
        check(component == 0, "unexpected readable ICE component");
        while (second.hasPendingDatagrams(component)) {
            const auto datagram = second.readDatagram(component);
            if (datagram == early)
                earlyReceived = true;
            else if (datagram == final)
                selectedReceived = true;
        }
    });

    first.startChecks();
    second.startChecks();

    QEventLoop exchangeLoop;
    QTimer     exchangePoll;
    QTimer     exchangeDeadline;
    exchangeDeadline.setSingleShot(true);
    QObject::connect(&exchangeDeadline, &QTimer::timeout, &exchangeLoop, &QEventLoop::quit);
    QObject::connect(&exchangePoll, &QTimer::timeout, &exchangeLoop, [&]() {
        if (!selectedSent && firstSelected && secondSelected) {
            selectedSent = true;
            first.writeDatagram(0, final);
        }

        const bool earlyDone = usingProtocolSignalsIce2 ? earlyReceived : true;
        if (firstReady && secondReady && earlyDone && selectedReceived)
            exchangeLoop.quit();
    });
    exchangePoll.start(5);
    exchangeDeadline.start(8000);
    exchangeLoop.exec();
    exchangePoll.stop();

    check(firstActivity > 0 && secondActivity > 0, "Validated ICE checks did not report incoming peer activity");
    check(firstReady && secondReady, "ICE never became writable");
    check(firstSelected && secondSelected, "ICE nomination did not eventually select a pair");
    check(selectedSent && selectedReceived, "data did not cross the selected pair");

    if (unfinishedStunDiscovery) {
        check(firstGatherCompletions == 1 && first.isLocalGatheringComplete(),
              "Final nomination failed to complete local ICE gathering exactly once");
        check(!firstGatherBeforeSelection, "Unresponsive STUN discovery unexpectedly finished before ICE nomination");

        // Reply only after final nomination. The STUN transaction was already
        // pending, so a real srflx discovery may finish after end-of-candidates.
        // RFC 8838 requires us not to trickle it to the remote agent.
        int lateCandidateSignals = 0;
        QObject::connect(&first, &Ice176::localCandidatesReady,
                         [&](const QList<Ice176::Candidate> &) { ++lateCandidateSignals; });
        check(silentStun.hasPendingDatagrams(), "The fake STUN server received no discovery request");
        auto datagram = silentStun.receiveDatagram();
        auto request  = StunMessage::fromBinary(datagram.data());
        check(!request.isNull() && request.mclass() == StunMessage::Request && request.method() == 1,
              "The fake STUN server received an invalid binding request");
        StunMessage reply;
        reply.setClass(StunMessage::SuccessResponse);
        reply.setMethod(request.method());
        reply.setMagic(request.magic());
        reply.setId(request.id());
        // MAPPED-ADDRESS = 127.0.0.42:60000, distinct from the host candidate.
        reply.setAttributes({ StunMessage::Attribute { 0x0001, QByteArray::fromHex("0001ea607f00002a") } });
        const auto packet = reply.toBinary(StunMessage::Fingerprint);
        check(silentStun.writeDatagram(packet, datagram.senderAddress(), datagram.senderPort()) == packet.size(),
              "Cannot return the delayed STUN response");
        QEventLoop lateResponseLoop;
        QTimer::singleShot(200, &lateResponseLoop, &QEventLoop::quit);
        lateResponseLoop.exec();
        check(lateCandidateSignals == 0, "ICE trickled a late candidate after end-of-candidates");
        check(firstGatherCompletions == 1, "Late STUN completion duplicated end-of-candidates");
    }

    if (usingProtocolSignalsIce2) {
        check(firstReadyBeforeSelection && secondReadyBeforeSelection,
              "ice2-signaled ICE did not expose the valid pair before nomination");
        check(earlySent && earlyReceived, "data did not cross the pre-nomination valid pair");
    } else {
        check(!firstReadyBeforeSelection && !secondReadyBeforeSelection,
              "non-ice2 ICE usage received a premature writable signal");
        check(!earlySent && !earlyReceived, "application data was sent before nomination without local ice2 signaling");
    }
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer qca;

    runPair(false);
    runPair(true);
    runPair(true, true);        // RFC 8863: credentials with no signaled remote candidates
    runPair(true, false, true); // Trickle end-of-candidates must survive an unanswered STUN discovery.

    qInfo("ICE valid-pair and unfinished discovery regressions passed");
    return 0;
}
