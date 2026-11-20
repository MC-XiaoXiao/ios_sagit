// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <IOKit/IOService.h>
#include <ClockControllerProtocol.h>
#include "WLANFirmwareAssets.h"
#include "WLANRadioWire.h"

class WLANMapper;
namespace WLAN {
class FirmwareClient;
class DeviceDMA;
class Radio;
class RegisterIO;
}

class WLANPlatformBackend {
    IOService *owner = nullptr, *provider = nullptr, *rpm = nullptr;
    WLANMapper *mapper = nullptr;
    WLAN::DeviceDMA *dma = nullptr;
    WLAN::FirmwareClient *firmware = nullptr;
    WLAN::Radio *radio = nullptr;
    WLAN::RegisterIO *registers = nullptr;
    WLAN::FirmwareConfiguration configuration{};
    WLAN::RadioWire::StationAddresses stationAddresses{};
    uint32_t rails = 0, clockSets = 0;
    uint64_t isolatedEpoch = 0, scanGeneration = 0, nextFirmwareCheck = 0;
    bool access = false, radioStarted = false, firmwareEnableAttempted = false;
    WLAN::LinkStatus association{};

    WLAN::Result vote(ClockController::Operation,uint32_t,uint64_t &,unsigned = 0);
    WLAN::Result setRails(bool);
    WLAN::Result setReferenceClock(bool);
    WLAN::Result verifyInterconnect();
    WLAN::Result acquireResource(WLAN::Resource,uint64_t);
    WLAN::Result releaseResource(WLAN::Resource,uint64_t);
    void publishMapperState();
    void publishRadioDiagnostics(const WLAN::Radio *);
    WLAN::Result join(const WLAN::RadioAssociationRequest &);
    static WLAN::Result isolate(void *,uint64_t);
    static bool accessible(void *);
public:
    bool bind(IOService *,IOService *,const WLAN::FirmwareAssets &);
    void unbind();
    WLAN::Result acquire(WLAN::Resource,uint64_t);
    WLAN::Result release(WLAN::Resource,uint64_t);
    bool uncertain(WLAN::Resource,uint64_t) const;
    bool ready() const;
    const uint8_t *nativeMAC() const;
    void setReceiveHandler(void *,void (*)(void *,const void *,size_t));
    WLAN::Result poll(uint64_t);
    WLAN::Result request(uint32_t,const void *,void *);
};
