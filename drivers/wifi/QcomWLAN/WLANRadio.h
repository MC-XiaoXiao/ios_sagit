// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "WLANAssociation.h"
#include "WLANDeviceCopyEngine.h"
#include "WLANRadioWire.h"
#include "WLANWPA2.h"

namespace WLAN {
// The owning work loop serializes all calls. MMIO and the WLAN IOMapper
// remain available through stop and destroy.
class Radio {
public:
    struct WMIDiagnostics {
        uint32_t revision = 0;
        bool serviceReadyReceived = false, readyReceived = false, readyStatusValid = false;
        bool readyAddressValid = false;
        RadioWire::AddressSource stationAddressSource = RadioWire::AddressSource::None;
        uint32_t readyStatus = 0;
        uint32_t advertisedCredits = 0, creditLimit = 0, creditSize = 0, controlCreditsReturned = 0;
        uint32_t httMajor = 0, httMinor = 0;
        bool fullRXReorder = false;
        uint64_t readyTimeMS = 0;
        uint32_t txCommand = 0, txBytes = 0, txCreditsNeeded = 0, txCreditsAvailable = 0, txInFlight = 0;
        uint64_t failureTimeMS = 0;
        uint32_t scanID = 0, scanEvents = 0, scanReason = 0;
        uint32_t beaconCount = 0, probeResponseCount = 0;
    };
private:
    using Buffer = DMABuffer<IOMemoryAPI>;
    using Span = RadioWire::Span;
    enum class Boot : uint8_t {
        Off, TargetReady, ConnectHTT, WaitHTT, ConnectWMI, WaitWMI, FinishHTC,
        ServiceReady, InitWMI, UnifiedReady, QueryHTT, WaitHTTVersion,
        AllocateHTT, ConfigureHTTBank, ConfigureHTTRX, ConfigureHTTAggregation,
        CreateStation, LoadChannels, VerifyChannels, WaitChannels, Ready, Fault
    };
    struct Pipe {
        DeviceCopyEngine *ring = nullptr;
        Buffer *packets = nullptr;
        unsigned next = 0, inFlight = 0;
    };
    struct Endpoint { uint16_t maximum = 0; uint8_t sequence = 0, id = 0; };
    RegisterIO &registers;
    DeviceDMA &dma;
    const RadioWire::StationAddresses &stationAddresses;
    Pipe pipes[CopyEngineCount]{};
    Endpoint control{256}, htt{}, wmi{};
    uint64_t generation = 0, bootDeadline = 0, scanDeadline = 0;
    unsigned creditLimit = 0, credits = 0, creditSize = 0;
    uint32_t scanID = 0;
    uint8_t mac[6]{};
    Boot boot = Boot::Off;
    Boot failureStage = Boot::Off;
    Result failure = Result::Success;
    RadioWire::ServiceReady service{};
    bool serviceReadyValid = false;
    WMIDiagnostics diagnostics{};
    RadioWire::MemoryChunk chunks[RadioWire::MaxMemoryChunks]{};
    Buffer *hostMemory[RadioWire::MaxMemoryChunks]{};
    unsigned chunkCount = 0;
    static constexpr unsigned HTTRingCount = 2048, HTTRXBufferBytes = 2048, HTTRXSlabCount = 4;
    static constexpr unsigned HTTRXSlotsPerSlab = HTTRingCount / HTTRXSlabCount;
    Buffer *readIndices = nullptr, *httBank = nullptr, *httRXRing = nullptr, *httTX = nullptr;
    Buffer *httRXSlabs[HTTRXSlabCount]{};
    unsigned httRXProducer = 0, httRXConsumer = 0;
    bool httRXOwned[HTTRingCount]{};
    uint16_t httRXSlots[HTTRingCount]{};
    uint8_t httVersion = 0;
    static constexpr unsigned HTTTXSlots = 32;
    bool httTXOwned[HTTTXSlots]{};
    static constexpr unsigned MgmtTXSlots = 50, MgmtTXFrameBytes = 160;
    static constexpr unsigned MgmtTXSlotBytes = (MgmtTXFrameBytes + 63) & ~63u;
    Buffer *wmiMgmtTX = nullptr;
    bool wmiMgmtTXOwned[MgmtTXSlots]{};
    unsigned nextMgmtTXSlot = 0;
    void *rxContext = nullptr;
    void (*rxHandler)(void *,const void *,size_t) = nullptr;
    uint8_t ethernetRX[HTTRXBufferBytes]{};
    enum class Join : uint8_t {
        Idle, Start, WaitStart, CreatePeer, WaitPeer, Authenticate, WaitAuthentication,
        Associate, WaitAssociation, ConfigurePeer, Up, VerifyUp, WaitUp, Associated,
        AuthorizePeer, VerifyAuthorize, WaitAuthorize, Authorized,
        Down, SendLeave, WaitLeaveTX, DeletePeer, WaitPeerDelete, Stop, WaitStop, Failed
    };
    enum class ManagementFrame { Authenticate, Associate, Leave };
    RadioAssociationRequest joining{};
    WPA2Supplicant supplicant;
    Join join = Join::Idle;
    uint64_t joinDeadline = 0;
    uint64_t leaveTXDeadline = 0;
    unsigned leaveTXDescriptor = UINT32_MAX;
    Association::ManagementRetry managementRetry;
    uint16_t assocID = 0, assocCapability = 0, assocBeaconInterval = 0, managementSequence = 0;
    uint16_t peerID = UINT16_MAX;
    uint32_t joinToken = 0, echoToken = 0;
    uint8_t assocRates[32]{}, assocRatesCount = 0;
    bool vdevStarted = false, peerCreated = false, vdevUp = false, joinFailed = false;
    bool peerUnmapped = false, peerDeleteResponse = false;
    bool keyPending = false, keyPendingPairwise = false, pairwiseKey = false, groupKey = false, authorizePending = false;
    uint8_t keyIndex = 0;
    uint8_t groupKeyMask = 0;
    uint64_t keyDeadline = 0, lastPoll = 0, keyPendingPN = 0;
    uint64_t receivePNs[5][17]{};
    uint16_t channels[RadioMaximumChannels]{};
    unsigned channelCount = 0;
    RadioScanRequest scanRequest{};
    RadioScanState scanning = RadioScanState::Idle;
    bool scanAbort = false;
    RadioBSS results[RadioMaximumResults];
    unsigned bssCount = 0;
    uint8_t command[2048 - RadioWire::HTCHeader - RadioWire::WMIHeader]{};

    Radio(RegisterIO &,DeviceDMA &,const RadioWire::StationAddresses &);
    ~Radio() = default;
    Result configurePipe(unsigned);
    Result refill(unsigned,unsigned);
    Result servicePipe(unsigned);
    Result send(unsigned,Endpoint &,uint32_t,Span);
    Result sendWMI(uint32_t,size_t);
    Result allocateHostMemory();
    Result configureReadIndices();
    Result allocateHTTBuffers();
    Result receiveHTT(Span);
    Result refillHTT(unsigned);
    void deliverHTT(Span,bool,unsigned);
    Result transmitHTT(Span,bool,bool,unsigned *descriptor = nullptr);
    Result transmitWMIMgmt(Span,unsigned *descriptor);
    void completeWMIMgmt(Span,bool);
    bool leaveTXPending() const { return join == Join::SendLeave || join == Join::WaitLeaveTX; }
    void completeLeaveTX(unsigned,uint32_t);
    Result advanceJoin(uint64_t);
    Result receiveJoin(uint32_t,Span,Span);
    Result managementTX(ManagementFrame,unsigned *descriptor = nullptr);
    Result receive(unsigned,Span);
    Result receiveControl(Span);
    Result receiveWMI(uint32_t,Span);
    Result advanceBoot();
    Result fail(Result);
    static const char *bootStageName(Boot);
    void loadChannelFrequencies();
    void recordBSS(Span,Span);
    bool hasChannel(uint16_t) const;
    Result release(Buffer *&);
public:
    static Radio *create(RegisterIO &,DeviceDMA &,const RadioWire::StationAddresses &);
    Result start(uint64_t epoch);
    Result poll(uint64_t epoch,uint64_t nowMS);
    Result stop(uint64_t epoch);
    Result destroy();
    bool ownsHardware() const { return generation != 0; }
    bool ready() const { return boot == Boot::Ready; }
    Boot bootStage() const { return boot; }
    const char *bootStageName() const { return bootStageName(boot); }
    const char *failureStageName() const { return boot == Boot::Fault ? bootStageName(failureStage) : nullptr; }
    Result bootError() const { return failure; }
    const WMIDiagnostics &wmiDiagnostics() const { return diagnostics; }
    const RadioWire::RegulatoryCapabilities *regulatoryCapabilities() const {
        return serviceReadyValid ? &service.capabilities : nullptr;
    }
    const uint8_t *macAddress() const { return ready() ? mac : nullptr; }
    Result scan(const RadioScanRequest &,uint64_t nowMS);
    RadioScanState scanState() const { return scanning; }
    unsigned resultCount() const { return bssCount; }
    const RadioBSS *result(unsigned i) const { return i < bssCount ? &results[i] : nullptr; }
    unsigned supportedChannelCount() const { return ready() ? channelCount : 0; }
    uint16_t supportedFrequency(unsigned i) const { return i < supportedChannelCount() ? channels[i] : 0; }
    bool dataReady() const { return ready() && httVersion == 3 && httTX && service.reorder; }
    Result sendEthernet(const void *,size_t);
    void setReceiveHandler(void *context,void (*handler)(void *,const void *,size_t)) { rxContext = context; rxHandler = handler; }
    Result associate(const RadioAssociationRequest &,uint64_t);
    Result disassociate(uint64_t,bool notifyAP = false);
    Result installKey(const RadioKey &);
    bool keysReady() const { return pairwiseKey && groupKey && !keyPending; }
    Result authorize();
    RadioLinkState linkState() const;
};
}
