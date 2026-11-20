// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOTimerEventSource.h>
#include <kern/thread_call.h>
#include "WLANLifecycle.h"
#include "WLANPlatform.h"
class OSData;
class WLANApple80211;

class QcomWLAN : public IOService {
    OSDeclareDefaultStructors(QcomWLAN);
    IOWorkLoop *fWorkLoop = nullptr;
    IOTimerEventSource *fTimer = nullptr;
    IOLock *fLock = nullptr;
    thread_call_t fPowerWorker = nullptr, fPollWorker = nullptr, fNativeWorker = nullptr;
    WLANApple80211 *fNative = nullptr;
    uint64_t fNativeEpoch = 0;
    unsigned fNativePolls = 0;
    bool fActive = false, fPMInitialized = false;
    bool fPMAllowsIO = true, fPMAckPending = false, fStopping = false;
    bool fWantsPower = false, fPinned = false, fRadioReady = false;
    uint32_t fMissing = WLAN::InitialMissing;
    OSData *fBoard = nullptr, *fFirmwareConfiguration = nullptr, *fBoardCatalog = nullptr;
    WLAN::FirmwareAssets fFirmwareAssets;
    WLANPlatformBackend fPlatform;
    WLAN::Lifecycle<WLANPlatformBackend> fLifecycle{fPlatform};
    static void poll(OSObject *,IOTimerEventSource *);
    static void pollWork(thread_call_param_t,thread_call_param_t);
    static void powerWork(thread_call_param_t,thread_call_param_t);
    static void nativeWork(thread_call_param_t,thread_call_param_t);
    static void receive(void *,const void *,size_t);
    WLANApple80211 *removeNative();
    void updateNativeReady(bool);
    IOReturn perform(uint32_t, uint64_t *, uint64_t);
    WLAN::Result changeRadioPower(bool);
    WLAN::State reportedState() const;
    void publishState();
    void cleanup();
    static bool validProvider(IOService *);
public:
    IOService *probe(IOService *, SInt32 *) APPLE_KEXT_OVERRIDE;
    bool start(IOService *) APPLE_KEXT_OVERRIDE;
    void stop(IOService *) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
    bool requestTerminate(IOService *, IOOptionBits) APPLE_KEXT_OVERRIDE;
    IOWorkLoop *getWorkLoop() const APPLE_KEXT_OVERRIDE;
    IOReturn setPowerState(unsigned long, IOService *) APPLE_KEXT_OVERRIDE;
    IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) APPLE_KEXT_OVERRIDE;
    IOReturn request(uint32_t, uint64_t *, uint64_t = 0);
    IOReturn radioRequest(uint32_t, const void *, void *);
};
