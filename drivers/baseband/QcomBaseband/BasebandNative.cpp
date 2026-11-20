// SPDX-License-Identifier: GPL-2.0-only
#include "BasebandNative.h"
#include "BasebandResourceIO.h"
#include "BasebandSecureIO.h"
#include "BasebandRegisters.h"
#include "BasebandQRTRTrace.h"
#include "BasebandAdmission.h"
#include "BasebandRMTFSIO.h"
#include "BasebandVolatileRMTFS.h"
#include "BasebandSysmon.h"
#include "BasebandShutdown.h"
#include "BasebandSSR.h"
#include "BasebandTFTP.h"
#include "BasebandTFTPIO.h"
#include "BasebandPDMapper.h"
#include "BasebandRFSA.h"
#include "BasebandFactoryWLANMAC.h"
#include "BasebandModemDiag.h"
#include <IOKit/IOLib.h>

namespace Baseband {
struct NativeController::Context {
    static constexpr uint32_t QRTRNode = 1, TFTPPort = 0x3003;
    IOService *owner; IOWorkLoop *loop;
    MemoryHandoff handoff;
    NativeActions actions;
    OSData *mbaData, *modemData;
    FirmwareImage mba, modem;
    NativeResources resources;
    NativeAssignment secure;
    NativeMemory memory;
    NativeSignals signals;
    NativeRMTFSStorage storage;
    VolatileRMTFSStorage volatileStorage;
    RMTFS::StorageIO *filesystem = nullptr;
    Region filesystemBuffer{};
    TFTP::Files files;
    QRTR::PortAllocator ports;
    QRTR::ControlPeer controlPeer;
    QRTR::ReceiveTrace qrtrTrace;
    FactoryWLANMAC factoryWLANMAC;
    uint64_t nextQRTRReport = 0;
    bool retainedQRTRPacket = false, reportedIPAService = false;
    Admission<Context> admission{*this};
    SMP2P::ReadyGate ready;
    uint64_t mssReadyTimeMS = 0;
    uint64_t ipaFirstMS = 0, ipaLastMS = 0, ipaQueryMS = 0, ipaSetupMS = 0, ipaChanges = 0;
    uint32_t ipaState = 0, ipaSeenBits = 0;
    bool ipaObserved = false, ipaPresent = false, ipaDirty = false;
    enum Abort : uint32_t { WatchdogAbort = 1, SignalAbort = 2 };
    uint32_t abort = 0;
    bool signalsBound = false, deasserted = false, pinned = false, activationAttempted = false;
    bool wlanOnly = false;
    bool linkStarted = false, stoppedByFault = false, gracefulStopping = false;
    bool reportedLocator = false, reportedWLANImage = false, reportedTransport = false;
    bool reportedCrashReason = false;
    uint64_t lastSignalPoll = 0, linkDeadline = 0;
    uint32_t signalState = 0;
    Result signalResult = Result::NotReady, transportResult = Result::NotReady;
    const char *transportStage = "unbound";
    struct Registers {
        Context &c;
        RegisterIO raw;
        const char *step = nullptr;
        bool sawXO = false, sawPBL = false, sawMBA = false;
        bool coreMayRun = false;
        uint32_t xo = 0, pbl = 0, mba = 0;
        explicit Registers(Context &owner) : c(owner) {}
        bool check() {
            if (__atomic_load_n(&c.abort, __ATOMIC_ACQUIRE)) return false;
            if (c.deasserted && raw.nowUS() - c.lastSignalPoll >= 100) {
                c.lastSignalPoll = raw.nowUS();
                const auto r = c.sample();
                if (r != Result::OK && r != Result::NotReady && r != Result::Busy) {
                    __atomic_fetch_or(&c.abort, SignalAbort, __ATOMIC_RELEASE); return false;
                }
            }
            return true;
        }
        bool read(unsigned s, uint32_t o, uint32_t &v) {
            const bool read = check() && raw.read(s, o, v);
            // Cache observations made by the boot protocol. Diagnostics
            // never access registers after shutdown or without clocks.
            if (s == 0 && o == Q6::XO) {
                step = "q6-xo";
                if (read) { sawXO = true; xo = v; }
            } else if (s == 1 && o == Q6::PBLStatus) {
                step = "pbl-status";
                if (read) { sawPBL = true; pbl = v; }
            } else if (s == 1 && o == Q6::MBAStatus) {
                switch (c.boot.state()) {
                case State::MBAStarting: step = "mba-status"; break;
                case State::Metadata: step = "mba-metadata"; break;
                case State::Loading: step = "mpss-load"; break;
                case State::Authenticating: step = "mpss-auth"; break;
                default: break;
                }
                if (read) { sawMBA = true; mba = v; }
            }
            return read;
        }
        bool write(unsigned s, uint32_t o, uint32_t v) {
            if (s == 1 && o == Q6::MBAImage) step = "q6-bootstrap";
            if (s == 1 && o == Q6::Command) step = v == 1 ? "mba-metadata" : "mpss-load";
            if (s == 0 && o == Q6::Power) step = "q6-power";
            if (!check()) return false;
            // Treat a failed/ambiguous STOP_CORE release as a possible DMA
            // start. Reset-only shutdown is allowed before this store.
            if (Q6::releasesCore(s, o, v)) coreMayRun = true;
            return raw.write(s, o, v);
        }
        void report() {
            if (step) c.owner->setProperty("BasebandQ6Step",step);
            if (sawXO) c.owner->setProperty("BasebandQ6XOStatus",xo,32);
            if (sawPBL) c.owner->setProperty("BasebandPBLStatus",pbl,32);
            if (sawMBA) c.owner->setProperty("BasebandMBAStatus",mba,32);
        }
        uint64_t nowUS() { return raw.nowUS(); }
        void delayUS(unsigned us) { raw.delayUS(us); }
    } registers{*this};
    Boot<Context, Registers> boot{*this, registers};
    GLINK::MemoryRing tx, rx;
    using Link = GLINK::Link<GLINK::MemoryRing>;
    Link *link = nullptr;
    QRTR::Router<Link> *router = nullptr;
    using FilesystemService = RMTFS::ServiceEndpoint<Link, RMTFS::StorageIO>;
    FilesystemService *rmtfs = nullptr;
    Sysmon::Client<Link> *sysmon = nullptr;
    SSR::Client<Link> *ssr = nullptr;
    TFTP::Server<Link> *tftp = nullptr;
    ModemDiag::Sink<Link> *modemDiag = nullptr;
    PDMapper::Server<Link> *locator = nullptr;
    RFSA::Server<Link> *rfsa = nullptr;
    unsigned serviceCursor = 0;
    IOService *wlanOwner = nullptr;
    uint32_t wlanPort = 0;
    uint64_t wlanDiscovery = 0;
    uint16_t wlanResponseID = 0;
    uint32_t wlanResponseBytes = 0;
    bool wlanFWReady = false, wlanMSAReady = false, wlanTimedOut = false;
    uint8_t wlanResponse[WLANModem::MaxPayload];
    Context(IOService *o, IOWorkLoop *l, const MemoryHandoff &h, OSData *b, OSData *m, const NativeActions &a)
        : owner(o), loop(l), handoff(h), actions(a), mbaData(b), modemData(m) {
        owner->retain(); loop->retain(); mbaData->retain(); modemData->retain();
    }
    ~Context() {
        delete modemDiag;
        resetWLAN(); delete rfsa; delete locator; delete tftp; delete ssr; delete sysmon; delete rmtfs; delete router; delete link;
        modemData->release(); mbaData->release(); loop->release(); owner->release();
    }
    void resetWLAN() {
        OSSafeReleaseNULL(wlanOwner);
        wlanPort = 0;
        wlanResponseID = 0;
        wlanResponseBytes = 0;
        wlanFWReady = wlanMSAReady = wlanTimedOut = false;
    }
    void onFactoryWLANMAC(const QRTR::Event &event) {
        uint8_t address[6];
        if (factoryWLANMAC.onEvent(handoff.epoch, event, address))
            owner->setProperty(FactoryWLANMAC::Property, address, sizeof(address));
    }
    void onWLANEvent(const QRTR::Event &event) {
        if (!wlanPort || event.client != wlanPort) return;
        switch (event.type) {
        case QRTR::EventType::Response:
            if (event.message.bytes > sizeof(wlanResponse)) { wlanTimedOut = true; return; }
            wlanResponseID = event.message.id;
            wlanResponseBytes = uint32_t(event.message.bytes);
            memcpy(wlanResponse, event.message.payload, wlanResponseBytes);
            break;
        case QRTR::EventType::Indication:
            if (event.message.id == WLANModem::FirmwareReady) wlanFWReady = true;
            if (event.message.id == WLANModem::MSAReady) wlanMSAReady = true;
            break;
        case QRTR::EventType::Timeout: wlanTimedOut = true; break;
        default: break;
        }
    }
    Result wlan(IOService *client, WLANModem::Request &request) {
        using Op = WLANModem::Operation;
        if (boot.state() != State::Running || stoppedByFault || !router || !link->connected())
            return request.operation == Op::Open ? Result::NotReady : Result::Stale;
        const uint64_t epoch = handoff.epoch, now = registers.raw.nowUS();
        if (request.operation == Op::Open) {
            if (wlanOwner) return Result::Busy;
            const auto r = router->open(epoch, WLANModem::Service, WLANModem::Version, 0, wlanPort);
            if (r == Result::NotReady && now >= wlanDiscovery) {
                router->rediscover(); wlanDiscovery = now + 1000000;
            }
            if (r != Result::OK) return r;
            wlanOwner = client; wlanOwner->retain(); request.port = wlanPort;
            return Result::OK;
        }
        if (client != wlanOwner || request.port != wlanPort) return Result::Stale;
        if (request.operation == Op::Close) {
            const auto r = router->close(epoch, wlanPort, now);
            if (r == Result::OK) resetWLAN();
            return r;
        }
        if (!router->clientReady(epoch, wlanPort)) return Result::Stale;
        switch (request.operation) {
        case Op::Check: return Result::OK;
        case Op::Submit: {
            if (wlanResponseID || wlanTimedOut) return Result::Busy;
            // The optional MAC_ADDR request uses the stock daemon's 3 s timeout.
            const uint64_t timeout = request.message == 0x33 ? 3000000 : 30000000;
            return router->request(epoch, wlanPort, request.message, request.payload, request.size, now, timeout);
        }
        case Op::Receive:
            if (wlanTimedOut) { wlanTimedOut = false; return Result::Timeout; }
            if (wlanResponseID) {
                if (wlanResponseBytes > request.size) return Result::Invalid;
                memcpy(request.payload, wlanResponse, wlanResponseBytes);
                request.size = wlanResponseBytes; request.message = wlanResponseID; request.type = QMI::Response;
                wlanResponseID = 0;
                return Result::OK;
            }
            if (!wlanFWReady && !wlanMSAReady) return Result::NotReady;
            request.size = 0; request.type = QMI::Indication;
            if (wlanFWReady) { request.message = WLANModem::FirmwareReady; wlanFWReady = false; }
            else { request.message = WLANModem::MSAReady; wlanMSAReady = false; }
            return Result::OK;
        default: return Result::Invalid;
        }
    }
    Result pin() {
        pinned = true; memory.quarantine(); storage.quarantine(); signals.disable();
        owner->setProperty("BasebandNativeQuarantined", true); return Result::Quarantined;
    }
    void observeIPA(const SMP2P::Observation &observation) {
        if (!observation.ipaValid || observation.restart || stoppedByFault ||
            (ipaObserved && ipaPresent == observation.ipaPresent && ipaState == observation.ipaState)) return;
        const auto nowMS = registers.raw.nowUS() / 1000;
        if (ipaObserved) ++ipaChanges;
        else ipaFirstMS = nowMS;
        ipaObserved = ipaDirty = true;
        ipaPresent = observation.ipaPresent;
        ipaState = observation.ipaState;
        ipaLastMS = nowMS;
        // The modem's IPA SMP2P entry uses bit 0 for clock query and bit 1 for setup ready.
        const uint32_t firstBits = ipaState & ~ipaSeenBits;
        if (firstBits & 1) ipaQueryMS = nowMS;
        if (firstBits & 2) ipaSetupMS = nowMS;
        ipaSeenBits |= ipaState;
    }
    Result sample() {
        SMP2P::Observation observation;
        signalResult = signals.sample(handoff.epoch, observation);
        if (signalResult == Result::NotReady) ready.invalidated();
        if (signalResult == Result::OK) {
            signalState = observation.state;
            signalResult = deasserted && observation.restart && boot.state() == State::Running ?
                Result::Stale : ready.observe(observation);
            if (ready.ready() && !mssReadyTimeMS) mssReadyTimeMS = registers.raw.nowUS() / 1000;
            if (mssReadyTimeMS) observeIPA(observation);
        }
        return signalResult;
    }
    void reportGLINK() {
        if (!link) return;
        owner->setProperty("BasebandGLINKPumpStep",GLINK::pumpStepName(link->lastPumpStep()));
        const auto &rxCursors = link->lastRXCursors();
        if (rxCursors.observed) {
            owner->setProperty("BasebandGLINKRxHead",rxCursors.head,32);
            owner->setProperty("BasebandGLINKRxTail",rxCursors.tail,32);
        }
        const auto &txCursors = link->lastTXCursors();
        if (txCursors.observed) {
            owner->setProperty("BasebandGLINKTxHead",txCursors.head,32);
            owner->setProperty("BasebandGLINKTxTail",txCursors.tail,32);
        }
        owner->setProperty("BasebandGLINKRxAvailable",link->lastRXAvailable(),32);
        owner->setProperty("BasebandGLINKRxFrames",link->rxFrames(),64);
        owner->setProperty("BasebandGLINKRxBytes",link->rxBytes(),64);
        owner->setProperty("BasebandGLINKNegotiation",link->negotiationState(),32);
        owner->setProperty("BasebandGLINKFeatures",link->negotiatedFeatures(),32);
        if (const auto *last = link->recentRX(0)) {
            owner->setProperty("BasebandGLINKRxCommand",uint32_t(last->command),32);
            owner->setProperty("BasebandGLINKRxChannel",uint32_t(last->channel),32);
            owner->setProperty("BasebandGLINKRxArgument",last->argument,32);
            owner->setProperty("BasebandGLINKRxWireBytes",last->wireBytes,32);
            if (last->hasFirstIntent) {
                owner->setProperty("BasebandGLINKRxIntentBytes",last->firstIntentBytes,32);
                owner->setProperty("BasebandGLINKRxIntentId",last->firstIntentId,32);
                if (last->intentValidation)
                    owner->setProperty("BasebandGLINKIntentValidation",last->intentValidation);
            } else {
                owner->removeProperty("BasebandGLINKRxIntentBytes");
                owner->removeProperty("BasebandGLINKRxIntentId");
                owner->removeProperty("BasebandGLINKIntentValidation");
            }
        }
        for (unsigned i = 0; i < GLINK::RXHistoryCount; ++i) {
            const auto *entry = link->recentRX(i);
            if (!entry) break;
            char key[32], line[128], extra[40]{};
            snprintf(key,sizeof(key),"BasebandGLINKRx%u",i);
            if (entry->openName[0]) snprintf(extra,sizeof(extra)," name=%s",entry->openName);
            else if (entry->hasFirstIntent)
                snprintf(extra,sizeof(extra)," intent=%u/%u",entry->firstIntentBytes,entry->firstIntentId);
            else if (entry->command == GLINK::TXData || entry->command == GLINK::TXDataContinue)
                snprintf(extra,sizeof(extra)," chunk=%u/%u",entry->chunk,entry->remaining);
            snprintf(line,sizeof(line),"cmd=%u ch=%u arg=0x%x t=%u q=%u n=%u s=%s r=%u c=%u%s",
                unsigned(entry->command),unsigned(entry->channel),entry->argument,entry->tail,entry->available,
                entry->wireBytes,GLINK::pumpStepName(entry->step),unsigned(entry->result),
                unsigned(entry->consumed),extra);
            owner->setProperty(key,line);
        }
    }
    void reportQRTR() {
        if (qrtrTrace.dirty || ipaDirty) nextQRTRReport = registers.raw.nowUS() + 1000000;
        if (ipaDirty) {
            char line[208];
            snprintf(line, sizeof(line), "present=%u value=0x%x seen=0x%x changes=%llu firstMS=%llu lastMS=%llu queryMS=%llu setupMS=%llu",
                unsigned(ipaPresent), ipaState, ipaSeenBits, (unsigned long long)ipaChanges,
                (unsigned long long)ipaFirstMS, (unsigned long long)ipaLastMS,
                (unsigned long long)ipaQueryMS, (unsigned long long)ipaSetupMS);
            ipaDirty = !owner->setProperty("BasebandIPASMP2P", line);
        }
        const auto &ipa = qrtrTrace.ipaServer;
        if (ipa.used && !reportedIPAService) {
            char line[96];
            snprintf(line, sizeof(line), "instance=0x%x node=%u port=0x%x firstMS=%llu", ipa.instance,
                ipa.node, ipa.port, (unsigned long long)qrtrTrace.ipaServerTimeMS);
            reportedIPAService = owner->setProperty("BasebandIPAService", line);
        }
        if (!qrtrTrace.dirty) return;
        qrtrTrace.dirty = false;
        owner->setProperty("BasebandQRTRRxControl", qrtrTrace.control, 64);
        owner->setProperty("BasebandQRTRRxData", qrtrTrace.data, 64);
        owner->setProperty("BasebandQRTRRxHello", qrtrTrace.hello, 64);
        owner->setProperty("BasebandQRTRRxNewServer", qrtrTrace.newServer, 64);
        if (modemDiag) {
            const auto &s = modemDiag->stats();
            owner->setProperty("BasebandDiagControlPublished",s.controlPublished);
            owner->setProperty("BasebandDiagDataPublished",s.dataPublished);
            owner->setProperty("BasebandDiagDCIPublished",s.dciPublished);
            owner->setProperty("BasebandDiagControlPackets",s.controlPackets,32);
            owner->setProperty("BasebandDiagDataPackets",s.dataPackets,32);
            owner->setProperty("BasebandDiagDCIPackets",s.dciPackets,32);
            owner->setProperty("BasebandDiagMalformedControl",s.malformedControlPackets,32);
            owner->setProperty("BasebandDiagFeatureReplies",s.featureReplies,32);
            owner->setProperty("BasebandDiagHandshakes",s.completedHandshakes,32);
            owner->setProperty("BasebandDiagResumes",s.resumeReplies,32);
            owner->setProperty("BasebandDiagDataBytes",s.discardedBytes,64);
            owner->setProperty("BasebandDiagDCIBytes",s.discardedDCIBytes,64);
            if (s.firstControlCommandValid) owner->setProperty("BasebandDiagFirstControl",s.firstControlCommand,32);
            else owner->removeProperty("BasebandDiagFirstControl");
            if (s.peerFeatureValid) owner->setProperty("BasebandDiagPeerFeatures",s.peerFeatureMask,32);
            else owner->removeProperty("BasebandDiagPeerFeatures");
            if (s.featureReplies) owner->setProperty("BasebandDiagHostFeatures",s.sentFeatureMask,32);
            else owner->removeProperty("BasebandDiagHostFeatures");
        }
        if (qrtrTrace.resumes) {
            char line[96];
            snprintf(line, sizeof(line), "peer=%u:0x%x accepted=%llu received=%llu", qrtrTrace.resumeNode,
                qrtrTrace.resumePort, (unsigned long long)qrtrTrace.acceptedResumes, (unsigned long long)qrtrTrace.resumes);
            owner->setProperty("BasebandQRTRLastResume", line);
        }
        owner->setProperty("BasebandPDMapperReadRequests", qrtrTrace.pdReads, 64);
        if (locator) {
            const auto &query = locator->lastQuery();
            owner->setProperty("BasebandPDMapperAnswers", query.completed, 64);
            if (query.completed) {
                owner->setProperty("BasebandPDMapperService", query.service);
                owner->setProperty("BasebandPDMapperDomains", uint32_t(query.domains), 32);
                owner->setProperty("BasebandPDMapperError", uint32_t(query.error), 32);
            }
        }
        owner->setProperty("BasebandTFTPRequests", qrtrTrace.tftpRequests, 64);
        owner->setProperty("BasebandTFTPReady", qrtrTrace.tftpReady);
        if (tftp) {
            owner->setProperty("BasebandTFTPCompleted", tftp->completed(), 32);
            owner->setProperty("BasebandTFTPRejected", tftp->rejected(), 32);
            owner->setProperty("BasebandTFTPTimeouts", tftp->timedOut(), 32);
            const auto &reads = tftp->wlanProgress();
            const auto &transfer = reads.latest();
            if (transfer.ordinal) {
                owner->setProperty("BasebandWLANImageStatCompletions", reads.statCompletions(), 64);
                owner->setProperty("BasebandWLANImageFullReads", reads.fullFileReads(), 64);
                char line[160];
                const char *source = transfer.path == TFTP::WLANReadProgress::Path::FirmwareImage ? "image" : "vendor";
                snprintf(line, sizeof(line), "%s file=%llu seek=%llu bytes=%llu ackBytes=%llu block=%u ack=%u/%u window=%u",
                    source, (unsigned long long)transfer.fileBytes, (unsigned long long)transfer.seek,
                    (unsigned long long)transfer.transferBytes, (unsigned long long)transfer.acknowledgedBytes(),
                    transfer.blockBytes, transfer.lastAck, transfer.finalBlock, transfer.window);
                owner->setProperty("BasebandWLANImageTransfer", line);
            }
        }
        if (rfsa) {
            owner->setProperty("BasebandRFSAReady", rfsa->published());
            owner->setProperty("BasebandRFSAAnswered", rfsa->answeredRequests(), 64);
        }
        if (rmtfs) {
            const auto &response = rmtfs->responseStats();
            owner->setProperty("BasebandRMTFSReady", rmtfs->published());
            owner->setProperty("BasebandRMTFSAnswers", response.count, 64);
            owner->setProperty("BasebandRMTFSReadWrites", response.readWrites, 64);
            if (response.count) {
                owner->setProperty("BasebandRMTFSRelative", response.relative);
                owner->setProperty("BasebandRMTFSCommand", uint32_t(response.command), 32);
                owner->setProperty("BasebandRMTFSError", uint32_t(response.error), 32);
            }
        }
        auto reportHeader = [&](const char *key, const QRTR::PacketHeader &header) {
            char detail[20]{};
            if (header.qmiID != UINT32_MAX) snprintf(detail, sizeof(detail), " qmi=0x%x", header.qmiID);
            char line[160];
            snprintf(line, sizeof(line), "v=%u t=%u src=%u:0x%x dst=%u:0x%x bytes=%u confirm=%u r=%u%s",
                header.version, header.type, header.sourceNode, header.sourcePort, header.destinationNode,
                header.destinationPort, header.bytes, unsigned(header.confirm), unsigned(header.result), detail);
            owner->setProperty(key, line);
        };
        if (qrtrTrace.first.type) reportHeader("BasebandQRTRFirst", qrtrTrace.first);
        if (qrtrTrace.firstHello.type) reportHeader("BasebandQRTRFirstHello", qrtrTrace.firstHello);
        for (unsigned i = 0; i < QRTR::ReceiveTrace::History; ++i) {
            const auto *header = qrtrTrace.atAge(i);
            if (!header) break;
            char key[24];
            snprintf(key, sizeof(key), "BasebandQRTRRx%u", i);
            reportHeader(key, *header);
        }
        const auto &server = qrtrTrace.lastServer;
        if (server.used) {
            char line[80];
            snprintf(line, sizeof(line), "service=0x%x instance=0x%x node=%u port=0x%x",
                server.service, server.instance, server.node, server.port);
            owner->setProperty("BasebandQRTRLastServer", line);
        }
    }
    void reportPeer() {
        constexpr uint32_t knownState = SMP2P::Ready | SMP2P::Fatal | SMP2P::Handover |
            SMP2P::StopAck | SMP2P::ShutdownAck;
        owner->setProperty("BasebandWatchdogSeen",bool(__atomic_load_n(&abort,__ATOMIC_ACQUIRE) & WatchdogAbort));
        owner->setProperty("BasebandSMP2PStage",signals.sampleStage());
        owner->setProperty("BasebandSMP2PResult",uint32_t(signalResult),32);
        owner->setProperty("BasebandSMP2PState",signalState & knownState,32);
        owner->setProperty("BasebandGLINKStage",transportStage);
        owner->setProperty("BasebandGLINKResult",uint32_t(transportResult),32);
        reportGLINK();
        reportQRTR();
    }
    void reportCrashReason() {
        if (!signalsBound || reportedCrashReason || (!(signalState & SMP2P::Fatal) &&
            !(__atomic_load_n(&abort,__ATOMIC_ACQUIRE) & WatchdogAbort))) return;
        char text[1025];
        uint32_t itemBytes = 0;
        const auto r = signals.crashReason(handoff.epoch, text, sizeof(text), itemBytes);
        owner->setProperty("BasebandCrashReasonResult", uint32_t(r), 32);
        owner->setProperty("BasebandCrashReasonBytes", itemBytes, 32);
        if (r == Result::OK) reportedCrashReason = owner->setProperty("BasebandCrashReason", text);
        else {
            uint32_t item = 0;
            const auto extra = signals.supplementalCrashReason(handoff.epoch, text, sizeof(text), item, itemBytes);
            owner->setProperty("BasebandSupplementalCrashResult", uint32_t(extra), 32);
            if (extra == Result::OK) {
                owner->setProperty("BasebandSupplementalCrashItem", item, 32);
                reportedCrashReason = owner->setProperty("BasebandSupplementalCrashText", text);
            }
        }
    }
    void recordBootFailure(Result r) {
        reportCrashReason();
        owner->setProperty("BasebandBootFailure",uint32_t(r),32);
        registers.report();
        reportPeer();
    }
    void recordBootCleanup(Result r) {
        owner->setProperty("BasebandBootCleanupResult",uint32_t(r),32);
    }
    Result admit(const BootLayout &layout) {
        owner->setProperty("BasebandBootStep","handoff-validation");
        MemoryHandoff current;
        const auto r = readMemoryHandoff(current);
        if (r != Result::OK) return r;
        uint8_t a[MemoryHandoff::MaxBytes], b[MemoryHandoff::MaxBytes];
        if (handoff.wireBytes() != current.wireBytes() || handoff.encode(a, handoff.wireBytes()) != Result::OK ||
            current.encode(b, current.wireBytes()) != Result::OK || memcmp(a, b, handoff.wireBytes()) ||
            layout.modem.address != handoff.layout.modem.address ||
            layout.modem.bytes != handoff.layout.modem.bytes || layout.mba.address != handoff.layout.mba.address ||
            layout.mba.bytes != handoff.layout.mba.bytes || layout.metadata.address != handoff.layout.metadata.address ||
            layout.metadata.bytes != handoff.layout.metadata.bytes) return Result::Invalid;
        owner->setProperty("BasebandBootStep","mss-preflight");
        return resources.preflight();
    }
    Result acquire() {
        return admission.acquire(handoff.layout);
    }
    Result acquireResources() {
        owner->setProperty("BasebandBootStep","mss-resource-acquire");
        return resources.acquire();
    }
    Result probeSecure() {
        owner->setProperty("BasebandBootStep","secure-ownership");
        return secure.probe();
    }
    Result confirmHost(const Region &r) { return secure.confirmHost(r); }
    Result mapConfirmedMemory() { return memory.bindConfirmed(handoff.layout); }
    bool hasAmbiguity() {
        return secure.quarantined() || resources.quarantined() || storage.quarantined() || volatileStorage.quarantined();
    }
    void closeSignals() { signals.close(); signalsBound = false; }
    bool closeMemory() {
        if (deasserted || (rmtfs && rmtfs->stopped() != Result::OK) || storage.retireShared(true) != Result::OK) return false;
        if (wlanOnly && secure.retireRFSA(true) != Result::OK) return false;
        filesystemBuffer = {};
        return memory.close();
    }
    Result releaseResources() { return resources.release(); }
    void disconnectRoutes() {
        if (modemDiag) modemDiag->disconnect();
        if (router) router->disconnect();
        factoryWLANMAC.start(0);
        resetWLAN();
        if (sysmon) sysmon->stopped();
        if (ssr) ssr->stopped();
        if (tftp) tftp->stopped();
        if (rfsa) {
            rfsa->stop();
            owner->setProperty("BasebandRFSAReady",false);
        }
        if (locator) {
            locator->stop();
            owner->setProperty("BasebandPDMapperReady",false);
        }
    }
    Result initializeSignals() {
        owner->setProperty("BasebandBootStep","smp2p-initialize");
        auto r = signals.bind(owner, loop, handoff.epoch, actions.smp, actions.glink, actions.watchdog, actions.watchdogFilter);
        signalsBound = true; // Failed bind may already have published AP data.
        if (r == Result::OK) {
            signals.captureSupplementalCrashBaseline(handoff.epoch);
            SMP2P::Observation before;
            owner->setProperty("BasebandSignalStep","smp2p-baseline");
            const auto sampled = signalResult = signals.sample(handoff.epoch, before, false);
            if (sampled == Result::OK || sampled == Result::NotReady) ready.baseline(sampled == Result::OK, before);
            else r = sampled;
        }
        if (r != Result::OK) return r;
        if (!wlanOnly) {
            r = storage.acquireShared(secure);
            if (r == Result::OK) filesystemBuffer = {RMTFS::SharedBase, RMTFS::SharedBytes};
        } else {
            // Sagit requests a 2 MiB DMA allocation in sharedmem-uio. Its
            // provider probes independently of PIL and serves only after sharing.
            const auto shared = secure.acquireRFSA(filesystemBuffer);
            owner->setProperty("BasebandRFSABufferResult", uint32_t(shared), 32);
            if (shared == Result::Quarantined || secure.quarantined()) return Result::Quarantined;
            if (filesystem) r = shared;
        }
        return r;
    }
    Result assign(const Region &region, Ownership from, Ownership to) {
        const auto r = secure.assign(region, from, to);
        if (r == Result::Quarantined) return pin();
        if (r != Result::OK) return r;
        if (memory.assigned(region, from, to) != Result::OK) return pin();
        return Result::OK;
    }
    bool copy(uint64_t a, const uint8_t *p, size_t n) { return !pinned && memory.copy(a, p, n); }
    bool zero(uint64_t a, size_t n) { return !pinned && memory.zero(a, n); }
    bool publish(uint64_t a, size_t n) { return !pinned && memory.publish(a, n); }
    Result stageMetadata(const FirmwareImage &image, const Region &r) { return memory.metadata(image, r); }
    Result deassertReset() {
        if (!signalsBound || pinned) return Result::NotReady;
        owner->setProperty("BasebandBootStep","mss-reset-release");
        signals.enable();
        activationAttempted = true;
        const auto r = resources.deassertReset();
        if (r == Result::OK) {
            deasserted = true; lastSignalPoll = 0;
            owner->setProperty("BasebandBootStep","q6-boot");
        }
        return r;
    }
    Result waitReady(uint64_t epoch, unsigned timeout) {
        if (epoch != handoff.epoch) return Result::Stale;
        owner->setProperty("BasebandBootStep","mss-wait-ready");
        const auto start = registers.raw.nowUS();
        auto report = [&](const char *reason) {
            owner->setProperty("BasebandReadyReason",reason);
            owner->setProperty("BasebandReadyElapsedMS",(registers.raw.nowUS() - start) / 1000,32);
            reportPeer();
        };
        auto finish = [&](Result r, const char *reason) { report(reason); return r; };
        uint64_t nextReport = start;
        for (unsigned polls = 0; polls <= timeout / 1000; ++polls) {
            const auto aborted = __atomic_load_n(&abort, __ATOMIC_ACQUIRE);
            if (aborted) return finish(Result::IO,aborted & WatchdogAbort ? "watchdog" : "smp2p");
            const auto r = sample();
            if (r != Result::OK && r != Result::NotReady && r != Result::Busy)
                return finish(r,r == Result::IO && (signalState & SMP2P::Fatal) ? "fatal-smp2p" : "smp2p");
            // READY is a boot event. GLINK and early TFTP can run while
            // waiting, but do not qualify an already observed READY.
            if (ready.ready()) {
                if (__atomic_load_n(&abort,__ATOMIC_ACQUIRE) & WatchdogAbort)
                    return finish(Result::IO,"watchdog");
                owner->setProperty("BasebandMSSReadyTimeMS",mssReadyTimeMS,64);
                return finish(Result::OK,"ready");
            }
            const auto transport = transportResult = pumpTransport(registers.raw.nowUS());
            if (transport != Result::OK && transport != Result::NotReady && transport != Result::Busy) {
                const bool watchdog = __atomic_load_n(&abort,__ATOMIC_ACQUIRE) & WatchdogAbort;
                return finish(transport,watchdog ? "watchdog" : "transport");
            }
            const auto now = registers.raw.nowUS();
            if (now >= nextReport) { report("awaiting"); nextReport = now + 250000; }
            if (now - start >= timeout) break;
            IOSleep(1);
        }
        return finish(Result::Timeout,"ready-timeout");
    }
    Result requestStop(uint64_t epoch, unsigned timeout) {
        if (epoch != handoff.epoch || !signalsBound) return Result::Stale;
        if (stoppedByFault || __atomic_load_n(&abort, __ATOMIC_ACQUIRE)) return Result::NotReady;
        gracefulStopping = true;
        ShutdownSequence<Context> sequence(*this); return sequence.run(epoch, timeout);
    }
    uint64_t shutdownNowUS() { return registers.raw.nowUS(); }
    bool shutdownAborted() const { return __atomic_load_n(&abort, __ATOMIC_ACQUIRE) != 0; }
    void shutdownDelayMS(unsigned ms) { IOSleep(ms); }
    Result beginGraceful(uint64_t epoch, uint64_t now, unsigned timeout) {
        return sysmon && linkStarted ? sysmon->shutdown(epoch, now, timeout) : Result::NotReady;
    }
    bool gracefulPending() const {
        return sysmon && (sysmon->state() == Sysmon::Phase::Selecting || sysmon->state() == Sysmon::Phase::Sending ||
                          sysmon->state() == Sysmon::Phase::Waiting);
    }
    Result gracefulOutcome() const { return sysmon ? sysmon->outcome() : Result::NotReady; }
    Result sampleStop(bool &ack) { const auto r = sample(); ack = r == Result::OK && (signalState & SMP2P::StopAck); return r; }
    Result stopBit(uint64_t epoch, bool requested) { return signals.stopRequest(epoch, requested); }
    Result pumpStop(uint64_t epoch, uint64_t now) { return epoch == handoff.epoch ? pumpTransport(now) : Result::Stale; }
    void recordGraceful(Result r) {
        owner->setProperty("BasebandSysmonShutdownResult", uint32_t(r), 32);
        owner->setProperty("BasebandSysmonTransport", uint32_t(sysmon ? sysmon->mode() : Sysmon::Mode::None), 32);
        owner->setProperty("BasebandSysmonQMIError", uint32_t(sysmon ? sysmon->qmiError() : 0), 32);
    }
    Result quiesceAndReset() {
        if (!stoppedByFault) reportQRTR();
        signals.disable();
        const auto r = resources.quiesceAndReset(registers.coreMayRun);
        if (r != Result::OK) return pin();
        deasserted = gracefulStopping = false; return Result::OK;
    }
    Result release() {
        return admission.release();
    }
    Result dispatchQRTR(const QRTR::Packet &packet,const void *data,size_t bytes,uint64_t now,QRTR::Event &event) {
        const uint64_t epoch = handoff.epoch;
        if (factoryWLANMAC.owns(packet, QRTRNode)) return factoryWLANMAC.feed(*router, epoch, data, bytes, now, event);
        if (QRTR::legacyResume(packet))
            return QRTR::feedLegacyResume(*router,packet,epoch,data,bytes,now,event,locator,rfsa,rmtfs,tftp);
        if (modemDiag) {
            if (modemDiag->owns(packet)) return modemDiag->feed(epoch,data,bytes,now);
            if (packet.type != QRTR::Data && packet.type != QRTR::ResumeTX) {
                const auto r = modemDiag->feed(epoch,data,bytes,now);
                if (r != Result::OK && r != Result::NotReady && r != Result::Unsupported) return r;
            }
        }
        if (rfsa) {
            if (rfsa->owns(packet)) return rfsa->feed(epoch,data,bytes,now);
            if (packet.type != QRTR::Data && packet.type != QRTR::ResumeTX) {
                const auto r = rfsa->feed(epoch,data,bytes,now);
                if (r != Result::OK && r != Result::NotReady && r != Result::Unsupported) return r;
            }
        }
        if (locator) {
            if (locator->owns(packet)) return locator->feed(epoch,data,bytes,now);
            if (packet.type != QRTR::Data && packet.type != QRTR::ResumeTX) {
                const auto r = locator->feed(epoch,data,bytes,now);
                if (r != Result::OK && r != Result::NotReady && r != Result::Unsupported) return r;
            }
        }
        return rmtfs ? QRTR::feedServices(*router,*rmtfs,*tftp,epoch,data,bytes,now,event) :
            QRTR::feedService(*router,*tftp,epoch,data,bytes,now,event);
    }
    Result feedQRTR(const uint8_t *data,size_t bytes,uint64_t now,QRTR::Event &event) {
        QRTR::Packet packet;
        const auto parsed = QRTR::parse(data,bytes,packet);
        if (parsed != Result::OK) return parsed;
        uint32_t qmiID = UINT32_MAX;
        bool pdRead = false, tftpRequest = false;
        if (!retainedQRTRPacket && packet.type == QRTR::Data) {
            const bool locatorPacket = locator && locator->owns(packet);
            if (locatorPacket || (rfsa && rfsa->owns(packet)) || (rmtfs && rmtfs->owns(packet))) {
                QMI::Message message;
                if (QMI::parse(packet.payload, packet.bytes, message, true) == Result::OK) {
                    qmiID = message.id;
                    pdRead = locatorPacket && message.type == QMI::Request && message.id == PDMapper::GetDomainList;
                }
            } else if (packet.destinationPort == TFTPPort && tftp->owns(packet) && packet.bytes >= 2) {
                const auto op = TFTP::be16(packet.payload);
                tftpRequest = op == TFTP::RRQ || op == TFTP::WRQ;
            }
        }
        const auto result = dispatchQRTR(packet,data,bytes,now,event);
        if (event.type == QRTR::EventType::Response || event.type == QRTR::EventType::Indication)
            qmiID = event.message.id;
        qrtrTrace.received(packet,data,result,retainedQRTRPacket,QRTRNode,qmiID,pdRead,tftpRequest,now / 1000);
        retainedQRTRPacket = result == Result::Busy;
        return result;
    }
    Result progressLocalServices(uint64_t now) {
        if (modemDiag) {
            const auto &stats = modemDiag->stats();
            const bool published = modemDiag->published();
            const auto handshakes = stats.completedHandshakes;
            const auto r = modemDiag->progress(handoff.epoch,now);
            if (r != Result::OK && r != Result::Busy && r != Result::NotReady) return r;
            if (published != modemDiag->published() || handshakes != stats.completedHandshakes)
                qrtrTrace.dirty = true;
        }
        if (rfsa) {
            const bool published = rfsa->published();
            const auto answered = rfsa->answeredRequests();
            const auto r = rfsa->progress(handoff.epoch,now);
            if (r != Result::OK && r != Result::Busy && r != Result::NotReady) return r;
            if (rfsa->published() != published || rfsa->answeredRequests() != answered) qrtrTrace.dirty = true;
        }
        if (!locator) return Result::OK;
        const auto completed = locator->lastQuery().completed;
        const auto r = locator->progress(handoff.epoch,now);
        if (completed != locator->lastQuery().completed) qrtrTrace.dirty = true;
        if (!reportedLocator && locator->published()) {
            reportedLocator = true;
            owner->setProperty("BasebandPDMapperReady",true);
        }
        return r == Result::Busy || r == Result::NotReady ? Result::OK : r;
    }
    Result pumpTransport(uint64_t now) {
        auto admit = [&](Result r) {
            return linkDeadline && now >= linkDeadline && (r == Result::Busy || r == Result::NotReady) ?
                Result::Timeout : r;
        };
        Result r;
        if (!link) {
            r = signals.bindRings(handoff.epoch, tx, rx);
            transportStage = signals.glinkStage();
            if (r != Result::OK) return admit(r);
            transportStage = "link-allocate";
            link = new Link(tx, rx); if (!link) return Result::NoMemory;
            r = link->addChannel(Sysmon::ChannelName); if (r != Result::OK) return r;
            r = link->addChannel(SSR::ChannelName); if (r != Result::OK) return r;
        }
        if (!linkStarted) {
            transportStage = "link-start";
            r = link->start(handoff.epoch, 1, now, true);
            if (r != Result::OK) return admit(r);
            transportStage = "router-start";
            router = new QRTR::Router<Link>(*link, &ports, &controlPeer); if (!router) return Result::NoMemory;
            r = router->start(handoff.epoch, QRTRNode, now); if (r != Result::OK) return r;
            if (wlanOnly) {
                modemDiag = new ModemDiag::Sink<Link>(*link,&controlPeer);
                if (!modemDiag) return Result::NoMemory;
                r = modemDiag->start(handoff.epoch,QRTRNode,0x3005,0x3006,0x3007,now);
                if (r != Result::OK) return r;
            }
            if (filesystem) {
                rmtfs = new FilesystemService(*link, *filesystem, &controlPeer);
                if (!rmtfs) return Result::NoMemory;
                r = rmtfs->start(handoff.epoch, QRTRNode, 0x3001, filesystemBuffer, now);
                if (r != Result::OK) return r;
            }
            if (filesystemBuffer.valid()) {
                rfsa = new RFSA::Server<Link>(*link, &controlPeer);
                if (!rfsa) return Result::NoMemory;
                r = rfsa->start(handoff.epoch, QRTRNode, 0x3004, filesystemBuffer, now);
                if (r != Result::OK) return r;
            }
            tftp = new TFTP::Server<Link>(*link, files, &ports, &controlPeer); if (!tftp) return Result::NoMemory;
            r = tftp->start(handoff.epoch, QRTRNode, TFTPPort, now); if (r != Result::OK) return r;
            if (wlanOnly) {
                locator = new PDMapper::Server<Link>(*link, &controlPeer);
                if (!locator) return Result::NoMemory;
                r = locator->start(handoff.epoch,QRTRNode,now);
                if (r != Result::OK) return r;
            }
            sysmon = new Sysmon::Client<Link>(*link, *router); if (!sysmon) return Result::NoMemory;
            r = sysmon->start(handoff.epoch, now); if (r != Result::OK) return r;
            ssr = new SSR::Client<Link>(*link); if (!ssr) return Result::NoMemory;
            r = ssr->start(handoff.epoch, now); if (r != Result::OK) return r;
            linkStarted = true;
            qrtrTrace.dirty = true;
        }
        for (unsigned batch = 0; batch < 4; ++batch) {
            if (__atomic_load_n(&abort, __ATOMIC_ACQUIRE)) return Result::IO;
            transportStage = "glink-pump";
            r = link->pump(handoff.epoch, now);
            if (r != Result::OK && r != Result::Busy && r != Result::NotReady) return r;
            if (!gracefulStopping && link->channelClosed("IPCRTR")) return Result::Stale;
            const uint8_t *data = nullptr; size_t bytes = 0;
            r = link->datagram(handoff.epoch, data, bytes);
            QRTR::Event event;
            if (r == Result::OK) {
                transportStage = "qrtr-receive";
                r = feedQRTR(data,bytes,now,event);
                if (r == Result::OK) {
                    sysmon->onEvent(handoff.epoch, event);
                    onWLANEvent(event);
                    onFactoryWLANMAC(event);
                }
                if (event.client && (r == Result::Stale || r == Result::Timeout)) r = Result::NotReady;
                // Unknown/stale QRTR destinations are not transmit
                // backpressure. Consume them so one unbound port cannot
                // block later nameservice discovery on the shared channel.
                if (r != Result::OK && r != Result::Busy && r != Result::Unsupported && r != Result::NotReady) return r;
                if (r != Result::Busy) { r = link->accept(handoff.epoch); if (r != Result::OK) return r; }
            } else if (r != Result::NotReady) return r;
            transportStage = "qrtr-services";
            if ((batch & 1) && (r = progressLocalServices(now)) != Result::OK) return r;
            const bool filesystemPublished = rmtfs && rmtfs->published();
            const auto filesystemAnswers = rmtfs ? rmtfs->responseStats().count : 0;
            r = rmtfs ? QRTR::progressServices(*router, *rmtfs, *tftp, serviceCursor, handoff.epoch, now, event) :
                QRTR::progressService(*router, *tftp, handoff.epoch, now, event);
            if (rmtfs && (rmtfs->published() != filesystemPublished || rmtfs->responseStats().count != filesystemAnswers))
                qrtrTrace.dirty = true;
            qrtrTrace.publishedTFTP(tftp->published());
            if (r != Result::OK && r != Result::Busy && r != Result::NotReady) return r;
            sysmon->onEvent(handoff.epoch, event);
            onWLANEvent(event);
            onFactoryWLANMAC(event);
            if (!(batch & 1) && (r = progressLocalServices(now)) != Result::OK) return r;
            r = sysmon->progress(handoff.epoch, now);
            if (r != Result::OK && r != Result::Busy && r != Result::NotReady) return r;
            r = ssr->progress(handoff.epoch, now);
            if (r != Result::OK && r != Result::Busy && r != Result::NotReady) return r;
        }
        if (wlanOnly && boot.state() == State::Running && !gracefulStopping && link->connected())
            factoryWLANMAC.progress(*router, handoff.epoch, now, link->transmitIdle());
        if (!reportedWLANImage && files.wlanImageRequested()) {
            reportedWLANImage = true;
            owner->setProperty("BasebandWLANImageRequested",true);
        }
        transportStage = link->connected() ? "ipcrtr-ready" : "ipcrtr-pending";
        return Result::OK;
    }
    Result progress() {
        if (__atomic_load_n(&abort, __ATOMIC_ACQUIRE)) return Result::IO;
        const auto r = sample();
        if (r != Result::OK && r != Result::NotReady && r != Result::Busy) return r;
        if (!ready.ready()) return Result::Stale;
        const auto now = registers.raw.nowUS();
        transportResult = pumpTransport(now);
        if (!reportedTransport && link && link->connected()) {
            reportedTransport = true;
            reportPeer();
        } else if (now >= nextQRTRReport) reportQRTR();
        return transportResult;
    }
};
NativeController::~NativeController() { close(); }
Result NativeController::wlan(IOService *client, WLANModem::Request &request) {
    return context ? context->wlan(client, request) : Result::NotReady;
}
Result NativeController::bind(IOService *owner, IOWorkLoop *loop, const MemoryHandoff &record,
                              OSData *mba, OSData *modem, const NativeActions &actions) {
    if (context || !owner || !owner->metaCast("QcomBaseband") || !loop || !record.valid() || !mba || !modem ||
        !actions.smp || !actions.glink || !actions.watchdog || !actions.watchdogFilter) return Result::Invalid;
    context = new Context(owner, loop, record, mba, modem, actions);
    if (!context) return Result::NoMemory;
    auto &c = *context;
    if (c.mba.parse(mba->getBytesNoCopy(), mba->getLength()) != Result::OK ||
        c.modem.parse(modem->getBytesNoCopy(), modem->getLength()) != Result::OK ||
        !c.registers.raw.bind(owner->getProvider())) { close(); return Result::Invalid; }
    auto r = c.resources.bind(owner, record.policy);
    RMTFS::StoragePolicy storagePolicy;
    c.wlanOnly = owner->getProvider()->getProperty("qcom,wlan-only") != nullptr;
    if (r == Result::OK) {
        if (c.wlanOnly) {
            r = readVolatileRMTFSPolicy(storagePolicy, record.epoch);
            if (r == Result::OK) c.filesystem = &c.volatileStorage;
            else if (r == Result::NotReady) r = Result::OK;
        } else {
            r = readRMTFSPolicy(storagePolicy, record.epoch);
            if (r == Result::OK) r = c.storage.bind(owner, storagePolicy, &c.abort);
            if (r == Result::OK) c.filesystem = &c.storage;
        }
    }
    if (r == Result::OK) r = readTFTPFiles(c.files, record);
    auto *matching = IOService::serviceMatching("QcomSCM");
    auto *scm = r == Result::OK && matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    OSSafeReleaseNULL(matching);
    if (r == Result::OK) r = scm ? c.secure.bind(owner, scm, record.layout, !c.wlanOnly) : Result::NotReady;
    OSSafeReleaseNULL(scm);
    if (r == Result::OK && c.filesystem == &c.volatileStorage) {
        r = c.volatileStorage.bind(owner, storagePolicy, c.secure, &c.abort);
        owner->setProperty("BasebandRMTFSSnapshotResult", uint32_t(r), 32);
    }
    if (r != Result::OK) close();
    return r;
}
Result NativeController::start() {
    if (!context) return Result::NotReady;
    auto &c = *context;
    c.owner->removeProperty("BasebandBootFailure");
    c.owner->removeProperty("BasebandBootCleanupResult");
    c.owner->removeProperty("BasebandRuntimeFailureTimeMS");
    c.owner->removeProperty("BasebandMSSReadyTimeMS");
    c.owner->removeProperty("BasebandIPAService");
    c.owner->removeProperty("BasebandIPASMP2P");
    c.reportedCrashReason = false;
    c.owner->removeProperty("BasebandCrashReason");
    c.owner->removeProperty("BasebandCrashReasonResult");
    c.owner->removeProperty("BasebandCrashReasonBytes");
    c.owner->removeProperty("BasebandSupplementalCrashResult");
    c.owner->removeProperty("BasebandSupplementalCrashItem");
    c.owner->removeProperty("BasebandSupplementalCrashText");
    c.owner->removeProperty(FactoryWLANMAC::Property);
    c.factoryWLANMAC.start(c.wlanOnly ? c.handoff.epoch : 0);
    const auto r = c.boot.start(c.handoff.epoch, c.mba, c.modem, c.handoff.layout);
    c.registers.report();
    if (r == Result::OK) c.linkDeadline = c.registers.raw.nowUS() + 5000000;
    if (r == Result::Quarantined) c.pin();
    return r;
}
void NativeController::watchdog() {
    if (context) __atomic_fetch_or(&context->abort, Context::WatchdogAbort, __ATOMIC_RELEASE);
}
Result NativeController::poll() {
    if (!context || context->boot.state() != State::Running || context->stoppedByFault) return Result::NotReady;
    const auto r = context->progress();
    if (r == Result::OK || r == Result::Busy || r == Result::NotReady) return r;
    const uint64_t failureTimeMS = context->registers.raw.nowUS() / 1000;
    if (__atomic_load_n(&context->abort,__ATOMIC_ACQUIRE) & Context::WatchdogAbort) {
        SMP2P::Observation observation;
        if (context->signals.sample(context->handoff.epoch, observation, false) == Result::OK)
            context->observeIPA(observation);
    }
    context->reportCrashReason();
    context->stoppedByFault = true; context->owner->setProperty("BasebandRuntimeFailure", uint32_t(r), 32);
    context->owner->setProperty("BasebandRuntimeFailureTimeMS", failureTimeMS, 64);
    context->reportPeer();
    const auto stopped = stop();
    return stopped == Result::OK ? r : Result::Quarantined;
}
Result NativeController::stop() {
    if (!context) return Result::OK;
    auto &c = *context; c.signals.disable();
    // Keep remote services available during graceful STOP_ACK: the peer may
    // submit its last NV writes before acknowledging. Admission disconnects
    // routes and closes handles only after mandatory AXI drain/reset.
    if (!c.boot.generation()) return Result::OK;
    const auto r = c.boot.stop(c.boot.generation());
    return r == Result::Quarantined ? c.pin() : r;
}
bool NativeController::quarantined() const {
    return context && (context->pinned || context->boot.quarantined() || context->hasAmbiguity() ||
        (context->rmtfs && context->rmtfs->quarantined()));
}
bool NativeController::canRetryBoot() const {
    return !quarantined() && (!context || (!context->activationAttempted &&
        !context->admission.held() && !context->boot.retainsResources()));
}
bool NativeController::close() {
    if (!context) return true;
    if (quarantined() || context->admission.held() || context->boot.retainsResources()) return false;
    context->signals.close();
    if (!context->storage.close() || !context->volatileStorage.close() || !context->memory.close() ||
        !context->secure.close() || !context->resources.close()) return false;
    delete context; context = nullptr; return true;
}
State NativeController::state() const {
    if (!context) return State::Offline;
    return context->stoppedByFault && context->boot.state() == State::Offline ? State::Faulted : context->boot.state();
}
uint64_t NativeController::generation() const { return context ? context->boot.generation() : 0; }
uint32_t NativeController::missing() const {
    if (!context) return InitialRequirements;
    uint32_t result = InitialRequirements & ~Firmware;
    if (context->boot.state() == State::Running) {
        result &= ~(ReservedMemory | SecureOwnership | Clocks | Reset | SMP2PTransport);
        if (context->link && context->link->connected()) result &= ~GLINKTransport;
        const auto &c = *context;
        if (c.tftp && c.tftp->published() && (!c.filesystem ||
            (c.filesystem->ready() && c.rmtfs && c.rmtfs->published()))) result &= ~RemoteFilesystem;
    }
    return result;
}
} // namespace Baseband
