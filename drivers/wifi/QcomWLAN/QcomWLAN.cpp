// SPDX-License-Identifier: BSD-2-Clause
#include "QcomWLAN.h"
#include "QcomWLANUserClient.h"
#include "WLANApple80211.h"
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/pwr_mgt/IOPM.h>
#include <kern/clock.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>

#define super IOService
OSDefineMetaClassAndStructors(QcomWLAN, super);
namespace {
IOReturn native(WLAN::Result result) {
    switch (result) {
    case WLAN::Result::Success: return kIOReturnSuccess;
    case WLAN::Result::Invalid: return kIOReturnBadArgument;
    case WLAN::Result::NotReady: return kIOReturnNotReady;
    case WLAN::Result::Busy: return kIOReturnBusy;
    case WLAN::Result::Unsupported: return kIOReturnUnsupported;
    case WLAN::Result::Timeout: return kIOReturnTimeout;
    default: return kIOReturnIOError;
    }
}
}

bool QcomWLAN::validProvider(IOService *provider) {
    if (!provider || !provider->metaCast("AppleARMIODevice")) return false;
    OSString *name = OSString::withCString("qcom,wcn3990-wifi");
    if (!name) return false;
    const bool matches = IODTCompareNubName(provider,name,static_cast<OSString **>(nullptr));
    name->release();
    if (!matches || (provider->getDeviceMemoryCount() != 1 && provider->getDeviceMemoryCount() != 2))
        return false;
    IOMemoryDescriptor *memory = provider->getDeviceMemoryWithIndex(0);
    if (!memory || memory->getPhysicalAddress() != WLAN::RegisterBase ||
        memory->getLength() != WLAN::RegisterSize) return false;
    auto *controllers = OSDynamicCast(OSArray,provider->getProperty("IOInterruptControllers"));
    auto *specifiers = OSDynamicCast(OSArray,provider->getProperty("IOInterruptSpecifiers"));
    if (!controllers || !specifiers || controllers->getCount() != WLAN::CopyEngineCount ||
        specifiers->getCount() != WLAN::CopyEngineCount) return false;
    for (unsigned i = 0; i < WLAN::CopyEngineCount; ++i) {
        auto *controller = OSDynamicCast(OSSymbol,controllers->getObject(i));
        auto *specifier = OSDynamicCast(OSData,specifiers->getObject(i));
        if (!controller || !specifier || !specifier->getLength()) return false;
    }
    return true;
}

IOService *QcomWLAN::probe(IOService *provider, SInt32 *score) {
    if (!super::probe(provider,score) || !validProvider(provider)) return nullptr;
    return this;
}

bool QcomWLAN::start(IOService *provider) {
    if (!super::start(provider)) return false;
    if (!validProvider(provider)) goto fail;
    {
        const auto copyData = [](IOService *service,const char *name) {
            auto *object = service->copyProperty(name);
            auto *data = OSDynamicCast(OSData,object);
            if (object && !data) object->release();
            return data;
        };
        fBoard = copyData(provider,"wlan-board-data");
        fFirmwareConfiguration = copyData(provider,"wlan-firmware-configuration");
        fBoardCatalog = copyData(provider,"wlan-board-catalog");
    }
    if (fBoardCatalog && fFirmwareAssets.bindCatalog(static_cast<const uint8_t *>(fBoardCatalog->getBytesNoCopy()),
            fBoardCatalog->getLength()) == WLAN::Result::Success) fMissing &= ~WLAN::BoardData;
    if (!fBoardCatalog && fBoard && fFirmwareConfiguration && fFirmwareAssets.bind(fFirmwareConfiguration->getBytesNoCopy(),
            fFirmwareConfiguration->getLength(),fBoard->getBytesNoCopy(),fBoard->getLength()) == WLAN::Result::Success)
        fMissing &= ~WLAN::BoardData;
    if (fPlatform.bind(this,provider,fFirmwareAssets) && provider->getDeviceMemoryCount() == 2) {
        fMissing &= ~WLAN::PlatformBackend;
        fWantsPower = true;
    }
    fLock = IOLockAlloc();
    fWorkLoop = IOWorkLoop::workLoop();
    fTimer = IOTimerEventSource::timerEventSource(this,poll);
    fPowerWorker = thread_call_allocate_with_options(powerWork,this,THREAD_CALL_PRIORITY_KERNEL,THREAD_CALL_OPTIONS_ONCE);
    fPollWorker = thread_call_allocate_with_options(pollWork,this,THREAD_CALL_PRIORITY_KERNEL,THREAD_CALL_OPTIONS_ONCE);
    fNativeWorker = thread_call_allocate_with_options(nativeWork,this,THREAD_CALL_PRIORITY_KERNEL,THREAD_CALL_OPTIONS_ONCE);
    if (!fLock || !fWorkLoop || !fTimer || !fPowerWorker || !fPollWorker || !fNativeWorker ||
        fWorkLoop->addEventSource(fTimer) != kIOReturnSuccess) goto fail;
    fLifecycle.attach(); fActive = true;
    setProperty("WLANTransportVersion",WLAN::ProtocolVersion,32);
    setProperty("WLANChipset","WCN3990");
    setProperty("WLANBus","SNOC");
    setProperty("WLANDMAAddressBits",WLAN::DMAAddressBits,32);
    setProperty("WLANNativeInterfaceReady",false);
    setProperty("WLANHardwareAccessEnabled",false);
    publishState();
    {
        static IOPMPowerState states[2] = {
            {1,0,0,0,0,0,0,0,0,0,0,0},
            {1,IOPMDeviceUsable,IOPMPowerOn,IOPMPowerOn,0,0,0,0,0,0,0,0}
        };
        PMinit(); fPMInitialized = true;
        provider->joinPMtree(this);
        if (registerPowerDriver(this,states,2) != kIOReturnSuccess) goto fail;
        if (fWantsPower) changePowerStateTo(1);
    }
    registerService();
    thread_call_enter(fPowerWorker);
    return true;
fail:
    cleanup(); super::stop(provider); return false;
}

WLAN::State QcomWLAN::reportedState() const {
    const auto state = fLifecycle.currentState();
    return state == WLAN::State::TransportReady && !fRadioReady ? WLAN::State::Starting : state;
}

void QcomWLAN::publishState() {
    const auto held = fLifecycle.resources();
    fRadioReady = fLifecycle.currentState() == WLAN::State::TransportReady && fPlatform.ready();
    if (held & WLAN::Firmware) fMissing &= ~WLAN::FirmwareService;
    else fMissing |= WLAN::FirmwareService;
    if (held & WLAN::DMA) fMissing &= ~WLAN::DeviceMapper;
    else fMissing |= WLAN::DeviceMapper;
    setProperty("WLANState",WLAN::stateName(reportedState()));
    setProperty("WLANTransportReady",fRadioReady);
    setProperty("WLANHardwareAccessEnabled",fRadioReady);
    setProperty("WLANMissingRequirements",fMissing,32);
    setProperty("WLANResourceMask",fLifecycle.resources(),32);
    setProperty("WLANGeneration",fLifecycle.epoch(),64);
    setProperty("WLANLastResult",uint32_t(fLifecycle.lastResult()),32);
    setProperty("WLANQuarantined",fPinned || (fLifecycle.currentState() == WLAN::State::Fault && held));
}

IOReturn QcomWLAN::perform(uint32_t selector, uint64_t *output, uint64_t value) {
    if (!fActive || isInactive() || __atomic_load_n(&fStopping,__ATOMIC_ACQUIRE)) return kIOReturnNotAttached;
    if (selector == WLAN::GetInfo) {
        if (!output) return kIOReturnBadArgument;
        output[0] = WLAN::ProtocolVersion; output[1] = WLAN::CopyEngineCount;
        output[2] = WLAN::DMAAddressBits; output[3] = WLAN::RegisterBase;
        output[4] = WLAN::RegisterSize; output[5] = fMissing;
    } else if (selector == WLAN::GetStatus) {
        if (!output) return kIOReturnBadArgument;
        output[0] = uint32_t(reportedState()); output[1] = fLifecycle.resources();
        output[2] = fLifecycle.epoch(); output[3] = uint32_t(fLifecycle.lastResult());
        output[4] = fMissing; output[5] = getProperty("WLANNativeInterfaceReady") == kOSBooleanTrue;
    } else if (selector == WLAN::SetPower) {
        if (value > 1) return kIOReturnBadArgument;
        if (value && (fMissing & WLAN::PlatformBackend)) return kIOReturnNotReady;
        fWantsPower = value != 0;
        if (fWantsPower && !__atomic_load_n(&fPMAllowsIO,__ATOMIC_ACQUIRE)) return kIOReturnNotReady;
        return native(changeRadioPower(fWantsPower));
    } else return kIOReturnUnsupported;
    return kIOReturnSuccess;
}

WLAN::Result QcomWLAN::changeRadioPower(bool enable) {
    if (enable) {
        if (fLifecycle.currentState() == WLAN::State::WaitingForResources)
            setProperty("WLANState","starting");
    } else fTimer->cancelTimeout();
    const auto result = enable ? fLifecycle.start() : fLifecycle.stop();
    if (enable && result == WLAN::Result::Success) fTimer->setTimeoutMS(1);
    if (!enable && fNative) thread_call_enter(fNativeWorker);
    publishState();
    if (enable && fLifecycle.currentState() == WLAN::State::WaitingForResources &&
        (result == WLAN::Result::NotReady || result == WLAN::Result::Busy || result == WLAN::Result::Timeout) &&
        __atomic_load_n(&fPMAllowsIO,__ATOMIC_ACQUIRE) && !__atomic_load_n(&fStopping,__ATOMIC_ACQUIRE)) {
        uint64_t deadline = 0;
        clock_interval_to_deadline(1000,kMillisecondScale,&deadline);
        thread_call_enter_delayed(fPowerWorker,deadline);
    }
    return result;
}

void QcomWLAN::poll(OSObject *object,IOTimerEventSource *) {
    auto *self = static_cast<QcomWLAN *>(object);
    if (!__atomic_load_n(&self->fStopping,__ATOMIC_ACQUIRE)) thread_call_enter(self->fPollWorker);
}

void QcomWLAN::pollWork(thread_call_param_t object,thread_call_param_t) {
    auto *self = static_cast<QcomWLAN *>(object);
    if (__atomic_load_n(&self->fStopping,__ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&self->fPMAllowsIO,__ATOMIC_ACQUIRE)) return;
    if (!IOLockTryLock(self->fLock)) {
        self->fTimer->setTimeoutMS(5);
        return;
    }
    const auto epoch = self->fLifecycle.epoch();
    if (self->fActive && self->fLifecycle.accepts(epoch)) {
        const auto result = self->fPlatform.poll(epoch);
        if (result != WLAN::Result::Success && result != WLAN::Result::Busy && result != WLAN::Result::NotReady) {
            self->fLifecycle.firmwareCrashed(epoch);
            self->publishState();
            if (self->fNative) thread_call_enter(self->fNativeWorker);
        } else {
            const bool readyChanged = self->fRadioReady != self->fPlatform.ready();
            if (readyChanged) self->publishState();
            if (readyChanged || ++self->fNativePolls >= 20) {
                self->fNativePolls = 0;
                if (self->fNative || self->fPlatform.nativeMAC()) thread_call_enter(self->fNativeWorker);
            }
            self->fTimer->setTimeoutMS(5);
        }
    }
    IOLockUnlock(self->fLock);
}

IOReturn QcomWLAN::request(uint32_t selector,uint64_t *output,uint64_t value) {
    if (!fLock) return kIOReturnNotAttached;
    if (selector == WLAN::SetPower) IOLockLock(fLock);
    else if (!IOLockTryLock(fLock)) return kIOReturnBusy;
    const auto result = perform(selector,output,value);
    IOLockUnlock(fLock);
    return result;
}

IOReturn QcomWLAN::radioRequest(uint32_t selector,const void *input,void *output) {
    if (!fLock) return kIOReturnNotAttached;
    if (!IOLockTryLock(fLock)) return kIOReturnBusy;
    auto result = kIOReturnNotAttached;
    if (fActive && !isInactive()) {
        const bool ready = fLifecycle.accepts(fLifecycle.epoch()) &&
            __atomic_load_n(&fPMAllowsIO,__ATOMIC_ACQUIRE);
        if (ready) result = native(fPlatform.request(selector,input,output));
        else if (selector == WLAN::GetLinkStatus && output) {
            *static_cast<WLAN::LinkStatus *>(output) = {};
            result = kIOReturnSuccess;
        } else result = kIOReturnNotReady;
    }
    IOLockUnlock(fLock);
    return result;
}

void QcomWLAN::powerWork(thread_call_param_t object,thread_call_param_t) {
    auto *self = static_cast<QcomWLAN *>(object);
    IOLockLock(self->fLock);
    const bool domainOn = __atomic_load_n(&self->fPMAllowsIO,__ATOMIC_ACQUIRE);
    if (self->fActive && !self->isInactive() && !__atomic_load_n(&self->fStopping,__ATOMIC_ACQUIRE)) {
        const bool enable = domainOn && self->fWantsPower;
        if (enable || self->fLifecycle.resources()) self->changeRadioPower(enable);
    }
    IOLockUnlock(self->fLock);
    if (!domainOn && __atomic_exchange_n(&self->fPMAckPending,false,__ATOMIC_ACQ_REL))
        self->acknowledgeSetPowerState();
}

void QcomWLAN::receive(void *object,const void *bytes,size_t length) {
    static_cast<WLANApple80211 *>(object)->receive(bytes,length);
}

WLANApple80211 *QcomWLAN::removeNative() {
    auto *native = fNative;
    fNative = nullptr;
    fNativeEpoch = 0;
    if (native) {
        fPlatform.setReceiveHandler(nullptr,nullptr);
        updateNativeReady(false);
    }
    return native;
}

void QcomWLAN::updateNativeReady(bool ready) {
    if (ready == !(fMissing & WLAN::NativeInterfaceABI)) return;
    if (ready) fMissing &= ~WLAN::NativeInterfaceABI;
    else fMissing |= WLAN::NativeInterfaceABI;
    setProperty("WLANNativeInterfaceReady",ready);
    setProperty("WLANMissingRequirements",fMissing,32);
}

void QcomWLAN::nativeWork(thread_call_param_t object,thread_call_param_t) {
    auto *self = static_cast<QcomWLAN *>(object);
    IOLockLock(self->fLock);
    const auto epoch = self->fLifecycle.epoch();
    const bool running = self->fActive && self->fLifecycle.accepts(epoch) &&
        !__atomic_load_n(&self->fStopping,__ATOMIC_ACQUIRE);
    const auto *address = running ? self->fPlatform.nativeMAC() : nullptr;
    if (!address || (self->fNative && self->fNativeEpoch != epoch)) {
        auto *native = self->removeNative();
        IOLockUnlock(self->fLock);
        if (native) { native->unpublish(); native->release(); }
        return;
    }
    if (self->fNative) {
        auto *native = self->fNative;
        native->retain();
        IOLockUnlock(self->fLock);
        native->refresh();
        const bool ready = native->networkReady();
        IOLockLock(self->fLock);
        if (self->fNative == native && self->fNativeEpoch == epoch)
            self->updateNativeReady(ready && self->fLifecycle.accepts(epoch));
        IOLockUnlock(self->fLock);
        native->release();
        return;
    }
    uint8_t mac[6];
    memcpy(mac,address,sizeof(mac));
    self->setProperty("WLANNativeAttachStage","attaching");
    IOLockUnlock(self->fLock);
    auto *native = WLANApple80211::publish(self,mac);
    if (!native) {
        self->setProperty("WLANNativeAttachStage","attach-failed");
        return;
    }
    IOLockLock(self->fLock);
    if (self->fActive && self->fLifecycle.accepts(epoch) && self->fPlatform.nativeMAC() &&
        !__atomic_load_n(&self->fStopping,__ATOMIC_ACQUIRE)) {
        self->fNative = native;
        self->fNativeEpoch = epoch;
        self->setProperty("WLANNativeAttachStage","attached");
        self->fPlatform.setReceiveHandler(native,receive);
        IOLockUnlock(self->fLock);
        native->registerService();
        return;
    }
    IOLockUnlock(self->fLock);
    native->unpublish(); native->release();
}

IOReturn QcomWLAN::setPowerState(unsigned long state,IOService *) {
    if (state > 1) return kIOReturnBadArgument;
    __atomic_store_n(&fPMAllowsIO,state != 0,__ATOMIC_RELEASE);
    if (!fPowerWorker || __atomic_load_n(&fStopping,__ATOMIC_ACQUIRE)) return IOPMAckImplied;
    if (!state) __atomic_store_n(&fPMAckPending,true,__ATOMIC_RELEASE);
    thread_call_enter(fPowerWorker);
    return state ? IOPMAckImplied : 120000000;
}
IOWorkLoop *QcomWLAN::getWorkLoop() const { return fWorkLoop; }

IOReturn QcomWLAN::newUserClient(task_t task, void *token, UInt32 type, OSDictionary *properties, IOUserClient **handler) {
    if (!handler) return kIOReturnBadArgument;
    *handler = nullptr;
    if (type != WLAN::DiagnosticClient) return kIOReturnUnsupported;
    if (IOUserClient::clientHasPrivilege(task,kIOClientPrivilegeAdministrator) != kIOReturnSuccess)
        return kIOReturnNotPrivileged;
    if (isInactive()) return kIOReturnNotAttached;
    auto *client = new QcomWLANUserClient;
    if (!client) return kIOReturnNoMemory;
    if (!client->initWithTask(task,token,type,properties)) { client->release(); return kIOReturnError; }
    if (!client->attach(this)) { client->release(); return kIOReturnNotAttached; }
    if (!client->start(this)) { client->detach(this); client->release(); return kIOReturnNotReady; }
    *handler = client; return kIOReturnSuccess;
}

void QcomWLAN::cleanup() {
    __atomic_store_n(&fStopping,true,__ATOMIC_RELEASE);
    if (fPMInitialized) { PMstop(); fPMInitialized = false; }
    if (fPowerWorker) thread_call_cancel_wait(fPowerWorker);
    if (fTimer && fWorkLoop && fTimer->getWorkLoop()) {
        fTimer->cancelTimeout();
        fWorkLoop->removeEventSource(fTimer);
    }
    if (fPollWorker) thread_call_cancel_wait(fPollWorker);
    if (fNativeWorker) thread_call_cancel_wait(fNativeWorker);
    if (fLock) {
        IOLockLock(fLock);
        fActive = false;
        auto *native = removeNative();
        const auto result = fLifecycle.detach();
        if (result == WLAN::Result::Success) fPlatform.unbind();
        else if (!fPinned) {
            fPinned = true; retain();
            setProperty("WLANQuarantined",true);
        }
        publishState();
        IOLockUnlock(fLock);
        if (native) { native->unpublish(); native->release(); }
    }
}

bool QcomWLAN::requestTerminate(IOService *provider,IOOptionBits options) {
    if (!fLock) return super::requestTerminate(provider,options);
    if (!IOLockTryLock(fLock)) return false;
    const bool idle = !fLifecycle.resources() && !fPinned;
    if (idle) __atomic_store_n(&fStopping,true,__ATOMIC_RELEASE);
    IOLockUnlock(fLock);
    if (!idle) return false;
    if (super::requestTerminate(provider,options)) return true;
    __atomic_store_n(&fStopping,false,__ATOMIC_RELEASE);
    thread_call_enter(fPowerWorker);
    return false;
}
void QcomWLAN::stop(IOService *provider) { cleanup(); super::stop(provider); }
void QcomWLAN::free() {
    cleanup();
    OSSafeReleaseNULL(fTimer); OSSafeReleaseNULL(fWorkLoop);
    if (fPowerWorker) { thread_call_free(fPowerWorker); fPowerWorker = nullptr; }
    if (fPollWorker) { thread_call_free(fPollWorker); fPollWorker = nullptr; }
    if (fNativeWorker) { thread_call_free(fNativeWorker); fNativeWorker = nullptr; }
    if (fLock) { IOLockFree(fLock); fLock = nullptr; }
    OSSafeReleaseNULL(fBoard); OSSafeReleaseNULL(fFirmwareConfiguration); OSSafeReleaseNULL(fBoardCatalog);
    super::free();
}
