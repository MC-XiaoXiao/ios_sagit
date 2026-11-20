// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <IOKit/IOService.h>
#include <sys/kpi_mbuf.h>

class IOKernelDebugger;
class IOOutputQueue;
class IONetworkMedium;
class IONetworkData;
class IONetworkInterface;
class IOMbufQueue;
struct IOPacketBufferConstraints;
struct ifnet_init_params;

enum IOMbufServiceClass : unsigned int;
enum IOEthernetControllerAVBState : unsigned int;

using IOOutputAction = UInt32 (OSObject::*)(mbuf_t, void *);

// The declarations preserve the arm64 22H374 IONetworkingFamily layout.
// Storage and inherited operations are owned by the original Apple Kext.
// Method signatures follow the IONetworkingFamily source published by Apple.
// https://github.com/apple-oss-distributions/IONetworkingFamily
class IONetworkController : public IOService {
    OSDeclareAbstractStructors(IONetworkController);
    uint64_t familyStorage[(272 - sizeof(IOService)) / sizeof(uint64_t)];

public:
    using Action = IOReturn (*)(void *, void *, void *, void *, void *);

    bool init(OSDictionary *properties = nullptr) override;
    void free() override;
    bool start(IOService *) override;
    void stop(IOService *) override;
    void systemWillShutdown(IOOptionBits) override;
    bool handleOpen(IOService *, IOOptionBits, void *) override;
    void handleClose(IOService *, IOOptionBits) override;
    bool handleIsOpen(const IOService *) const override;
    IOReturn message(UInt32, IOService *, void *) override;
    IOReturn setAggressiveness(unsigned long, unsigned long) override;

    virtual IOReturn executeCommand(OSObject *, Action, void *, void *, void *, void *, void *);
    virtual UInt32 outputPacket(mbuf_t, void *);
    virtual UInt32 getFeatures() const;
    virtual const OSString *newVendorString() const;
    virtual const OSString *newModelString() const;
    virtual const OSString *newRevisionString() const;
    virtual const IONetworkMedium *getSelectedMedium() const;
    virtual const OSDictionary *getMediumDictionary() const;
    virtual OSDictionary *copyMediumDictionary() const;
    virtual IOOutputAction getOutputHandler() const;
    virtual IOReturn doEnable(IOService *);
    virtual IOReturn doDisable(IOService *);
    virtual IOCommandGate *getCommandGate() const;
    virtual IOReturn getHardwareAddress(void *, UInt32 *) = 0;
    virtual IOReturn setHardwareAddress(const void *, UInt32) = 0;
    virtual IOReturn enable(IOService *);
    virtual IOReturn disable(IOService *);
    virtual IOReturn setMaxPacketSize(UInt32);
    virtual IOReturn getMaxPacketSize(UInt32 *) const = 0;
    virtual IOReturn getMinPacketSize(UInt32 *) const = 0;
    virtual IOReturn selectMedium(const IONetworkMedium *);
    virtual IOReturn selectMediumWithName(const OSSymbol *);
    virtual IOReturn getPacketFilters(const OSSymbol *, UInt32 *) const = 0;
    virtual IOReturn enablePacketFilter(const OSSymbol *, UInt32, UInt32, IOOptionBits) = 0;
    virtual IOReturn disablePacketFilter(const OSSymbol *, UInt32, UInt32, IOOptionBits) = 0;
    virtual IOOutputQueue *getOutputQueue() const;
    virtual void getPacketBufferConstraints(IOPacketBufferConstraints *) const;
    virtual mbuf_t allocatePacket(UInt32);
    virtual mbuf_t copyPacket(mbuf_t, UInt32);
    virtual mbuf_t replacePacket(mbuf_t *, UInt32);
    virtual mbuf_t replaceOrCopyPacket(mbuf_t *, UInt32, bool *);
    virtual void freePacket(mbuf_t, IOOptionBits);
    virtual UInt32 releaseFreePackets();
    virtual IOReturn getChecksumSupport(UInt32 *, UInt32, bool);
    virtual bool setChecksumResult(mbuf_t, UInt32, UInt32, UInt32, UInt32, UInt32);
    virtual void getChecksumDemand(mbuf_t, UInt32, UInt32 *, void *, void *);
    virtual bool publishMediumDictionary(const OSDictionary *);
    virtual bool setSelectedMedium(const IONetworkMedium *);
    virtual bool setLinkStatus(UInt32, const IONetworkMedium * = nullptr, UInt64 = 0, OSData * = nullptr);
    virtual IOReturn registerWithPolicyMaker(IOService *);
    virtual bool createWorkLoop();
    virtual IOReturn prepare();
    virtual bool publishProperties();
    virtual OSObject *getCommandClient() const;
    virtual IOReturn enable(IONetworkInterface *);
    virtual IOReturn disable(IONetworkInterface *);
    virtual bool attachInterface(IONetworkInterface **, bool);
    virtual void detachInterface(IONetworkInterface *, bool);
    virtual IONetworkInterface *createInterface() = 0;
    virtual bool configureInterface(IONetworkInterface *);
    virtual IOOutputQueue *createOutputQueue();
    virtual IOReturn enable(IOKernelDebugger *);
    virtual IOReturn disable(IOKernelDebugger *);
    virtual bool attachDebuggerClient(IOKernelDebugger **);
    virtual void detachDebuggerClient(IOKernelDebugger *);
    virtual void receivePacket(void *, UInt32 *, UInt32);
    virtual void sendPacket(void *, UInt32);
    virtual UInt32 getDebuggerLinkStatus();
    virtual bool setDebuggerMode(bool);
    virtual void outputStart(IONetworkInterface *, IOOptionBits);
    virtual IOReturn setInputPacketPollingEnable(IONetworkInterface *, bool);
    virtual void pollInputPackets(IONetworkInterface *, uint32_t, IOMbufQueue *, void *);
    virtual IOReturn networkInterfaceNotification(IONetworkInterface *, uint32_t, void *);
    virtual mbuf_t allocatePacketNoWait(UInt32);
    virtual IOReturn setHardwareAssists(UInt32, UInt32);
};

struct IOEthernetAddress { UInt8 bytes[6]; };

class IOEthernetController : public IONetworkController {
    OSDeclareAbstractStructors(IOEthernetController);
    uint64_t ethernetStorage;

public:
    struct IOEthernetAVBPacket;
    struct IOEthernetAVBIngressFilterElement;
    using avb_packet_callback_t = void (*)(void *, IOEthernetAVBPacket *);

    bool init(OSDictionary *properties = nullptr) override;
    void free() override;
    IOReturn getHardwareAddress(void *, UInt32 *) override;
    IOReturn setHardwareAddress(const void *, UInt32) override;
    IOReturn getMaxPacketSize(UInt32 *) const override;
    IOReturn getMinPacketSize(UInt32 *) const override;
    IOReturn getPacketFilters(const OSSymbol *, UInt32 *) const override;
    IOReturn enablePacketFilter(const OSSymbol *, UInt32, UInt32, IOOptionBits) override;
    IOReturn disablePacketFilter(const OSSymbol *, UInt32, UInt32, IOOptionBits) override;
    bool publishProperties() override;
    IONetworkInterface *createInterface() override;

    virtual IOReturn getPacketFilters(UInt32 *) const;
    virtual IOReturn getHardwareAddress(IOEthernetAddress *) = 0;
    virtual IOReturn setHardwareAddress(const IOEthernetAddress *);
    virtual IOReturn setMulticastMode(bool);
    virtual IOReturn setMulticastList(IOEthernetAddress *, UInt32);
    virtual IOReturn setPromiscuousMode(bool);
    virtual IOReturn setWakeOnMagicPacket(bool);
    virtual bool getVlanTagDemand(mbuf_t, UInt32 *);
    virtual void setVlanTag(mbuf_t, UInt32);
    virtual IOReturn setAVBControllerState(IOEthernetControllerAVBState);
    virtual IOReturn transmitRealtimePackets(uint32_t, IOEthernetAVBPacket **, uint32_t, bool, uint32_t *);
    virtual IOReturn cleanupTransmitQueue(uint32_t);
    virtual IOReturn setRealtimeReceiveQueueFilter(uint32_t, IOEthernetAVBIngressFilterElement *, uint32_t);
    virtual IOReturn getRealtimeReceiveQueueFilter(uint32_t, IOEthernetAVBIngressFilterElement *, uint32_t *);
    virtual IOReturn setRealtimeReceiveQueuePacketHandler(uint32_t, avb_packet_callback_t, void *);
    virtual IOReturn setRealtimeReceiveDestinationMACList(uint32_t, IOEthernetAddress *, int);
    virtual IOReturn transmitTimeSyncPacket(IOEthernetAVBPacket *, uint64_t);
};

class IONetworkInterface : public IOService {
    OSDeclareAbstractStructors(IONetworkInterface);
    uint64_t familyStorage[(272 - sizeof(IOService)) / sizeof(uint64_t)];

public:
    void free() override;
    bool serializeProperties(OSSerialize *) const override;
    bool requestTerminate(IOService *, IOOptionBits) override;
    bool willTerminate(IOService *, IOOptionBits) override;
    bool handleOpen(IOService *, IOOptionBits, void *) override;
    void handleClose(IOService *, IOOptionBits) override;
    bool handleIsOpen(const IOService *) const override;
    IOReturn message(UInt32, IOService *, void *) override;
    IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **) override;
    IOReturn powerStateWillChangeTo(IOPMPowerFlags, unsigned long, IOService *) override;
    IOReturn powerStateDidChangeTo(IOPMPowerFlags, unsigned long, IOService *) override;

    virtual bool isPrimaryInterface() const;
    virtual bool init(IONetworkController *);
    virtual bool isRegistered() const;
    virtual UInt32 getInterfaceState() const;
    virtual IONetworkController *getController() const;
    virtual UInt32 inputPacket(mbuf_t, UInt32, IOOptionBits = 0, void * = nullptr);
    virtual UInt32 flushInputQueue();
    virtual UInt32 clearInputQueue();
    virtual bool inputEvent(UInt32, void *);
    virtual bool registerOutputHandler(OSObject *, IOOutputAction);
    virtual const char *getNamePrefix() const = 0;
    virtual UInt8 getInterfaceType() const;
    virtual UInt32 getMaxTransferUnit() const;
    virtual UInt16 getFlags() const;
    virtual UInt32 getExtraFlags() const;
    virtual UInt8 getMediaAddressLength() const;
    virtual UInt8 getMediaHeaderLength() const;
    virtual UInt16 getUnitNumber() const;
    virtual bool addNetworkData(IONetworkData *);
    virtual bool removeNetworkData(const OSSymbol *);
    virtual bool removeNetworkData(const char *);
    virtual IONetworkData *getNetworkData(const char *) const;
    virtual IONetworkData *getNetworkData(const OSSymbol *) const;
    virtual bool setInterfaceType(UInt8);
    virtual bool setMaxTransferUnit(UInt32);
    virtual bool setFlags(UInt16, UInt16);
    virtual bool setExtraFlags(UInt32, UInt32);
    virtual bool setMediaAddressLength(UInt8);
    virtual bool setMediaHeaderLength(UInt8);
    virtual bool setUnitNumber(UInt16);
    virtual void lock();
    virtual void unlock();
    virtual bool controllerDidOpen(IONetworkController *);
    virtual void controllerWillClose(IONetworkController *);
    virtual SInt32 performCommand(IONetworkController *, unsigned long, void *, void *);
    virtual ifnet_t getIfnet() const;
    virtual bool initIfnet(struct ifnet *);
    virtual bool handleClientOpen(IOService *, IOOptionBits, void *);
    virtual void handleClientClose(IOService *, IOOptionBits);
    virtual UInt32 setInterfaceState(UInt32, UInt32);
    virtual IOReturn controllerWillChangePowerState(IONetworkController *, IOPMPowerFlags, UInt32, IOService *);
    virtual IOReturn controllerDidChangePowerState(IONetworkController *, IOPMPowerFlags, UInt32, IOService *);
    virtual IOReturn attachToDataLinkLayer(IOOptionBits, void *);
    virtual void detachFromDataLinkLayer(IOOptionBits, void *);
    virtual void feedPacketInputTap(mbuf_t);
    virtual void feedPacketOutputTap(mbuf_t);
    virtual bool initIfnetParams(struct ifnet_init_params *);
    virtual IOReturn configureOutputPullModel(uint32_t, IOOptionBits, uint32_t, uint32_t, uint32_t);
    virtual IOReturn configureInputPacketPolling(uint32_t, IOOptionBits);
    virtual void reportDataTransferRates(uint64_t, uint64_t, uint64_t, uint64_t);
    virtual IOReturn dequeueOutputPackets(uint32_t, mbuf_t *, mbuf_t *, uint32_t *, uint64_t *);
    virtual IOReturn dequeueOutputPacketsWithServiceClass(uint32_t, IOMbufServiceClass, mbuf_t *, mbuf_t *, uint32_t *, uint64_t *);
    virtual IOReturn enqueueInputPacket(mbuf_t, IOMbufQueue *, IOOptionBits);

    bool setInterfaceSubType(uint32_t);
};

class IOEthernetInterface : public IONetworkInterface {
    OSDeclareDefaultStructors(IOEthernetInterface);
    uint64_t ethernetStorage[7];

public:
    void free() override;
    bool willTerminate(IOService *, IOOptionBits) override;
    bool init(IONetworkController *) override;
    bool inputEvent(UInt32, void *) override;
    const char *getNamePrefix() const override;
    bool controllerDidOpen(IONetworkController *) override;
    void controllerWillClose(IONetworkController *) override;
    SInt32 performCommand(IONetworkController *, unsigned long, void *, void *) override;
    IOReturn controllerWillChangePowerState(IONetworkController *, IOPMPowerFlags, UInt32, IOService *) override;
    IOReturn controllerDidChangePowerState(IONetworkController *, IOPMPowerFlags, UInt32, IOService *) override;
    IOReturn attachToDataLinkLayer(IOOptionBits, void *) override;
    void feedPacketInputTap(mbuf_t) override;
    void feedPacketOutputTap(mbuf_t) override;
    bool initIfnetParams(struct ifnet_init_params *) override;
};

static_assert(sizeof(IOService) == 136);
static_assert(sizeof(IONetworkController) == 272 && sizeof(IOEthernetController) == 280);
static_assert(sizeof(IONetworkInterface) == 272 && sizeof(IOEthernetInterface) == 328);
