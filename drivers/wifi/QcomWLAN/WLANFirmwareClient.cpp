// SPDX-License-Identifier: GPL-2.0-only
#include "WLANFirmwareClient.h"
#include "WLANRadioWire.h"
#include "WLANTarget.h"
#include "../../baseband/QcomBaseband/BasebandSecure.h"
#include "../../security/QcomSCM/SMCCC.h"
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOBufferAllocation.h>
#include <SecureMonitorAction.h>
#include <WLANModemProtocol.h>

namespace WLAN {
namespace {
constexpr uint64_t CommandBytes = 16384;
constexpr uint64_t QMITimeout = 30000; // ICNSS/WCN3990 WLFW reply timeout
constexpr uint64_t MACAddressTimeout = 3000; // cnss-daemon MAC_ADDR reply timeout
constexpr uint64_t DiscoveryTimeout = 30000;
using WLANModem::Operation;
uint64_t nowMS() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
IOService *service(const char *name) {
    auto *matching = IOService::serviceMatching(name);
    auto *peer = matching ? IOService::waitForMatchingService(matching, 1000000000ULL) : nullptr;
    OSSafeReleaseNULL(matching);
    return peer;
}
Result ioResult(IOReturn result) {
    switch (result) {
    case kIOReturnSuccess: return Result::Success;
    case kIOReturnBusy: return Result::Busy;
    case kIOReturnNotReady: return Result::NotReady;
    case kIOReturnBadArgument: return Result::Invalid;
    case kIOReturnTimeout: return Result::Timeout;
    case kIOReturnUnsupported: return Result::Unsupported;
    default: return Result::Fault;
    }
}
struct Monitor {
    void smc(Baseband::Secure::Registers &frame) {
        QcomSecure::Registers native{};
        for (unsigned i = 0; i < 8; ++i) native.x[i] = frame.x[i];
        QcomSecure::smc(native);
        for (unsigned i = 0; i < 8; ++i) frame.x[i] = native.x[i];
    }
    void delayMS(unsigned ms) { IOSleep(ms); }
    bool publish(const void *,uint64_t,size_t) { __asm__ volatile("dsb sy" ::: "memory"); return true; }
};
}

struct FirmwareClient::State {
    IOService *owner, *modem, *scm;
    IOBufferMemoryDescriptor *command;
    const uint64_t msaAddress;
    const uint32_t msaBytes;
    uint64_t epoch = 0;
    uint32_t port = 0;
    uint32_t boardSegmentsAccepted = 0;
    bool firmwareReady = false, msaReady = false;
    bool regionShared[2]{};
    bool scmQuarantined = false;
    uint8_t reply[QMI::MaximumPayload]{};
    Monitor monitor;
    Baseband::Secure::Assignment<Monitor> assignment;
    WLFW<State> firmware{*this};
    struct AssignArguments {
        State &state;
        Baseband::Region region;
        bool wasShared, share, secure;
        Baseband::Result result = Baseband::Result::NotReady;
        static int32_t run(void *context) {
            auto &a = *static_cast<AssignArguments *>(context);
            a.result = a.state.assignment.probe();
            if (a.result == Baseband::Result::OK)
                a.result = a.state.assignment.changeWLAN(a.region,a.wasShared,a.share,a.secure);
            return a.result == Baseband::Result::Quarantined ? kIOReturnNotResponding : kIOReturnSuccess;
        }
    };
    State(IOService *o,IOService *m,IOService *s,IOBufferMemoryDescriptor *buffer,
          uint64_t physical,uint64_t msa,uint32_t bytes)
        : owner(o),modem(m),scm(s),command(buffer),msaAddress(msa),msaBytes(bytes),
          assignment(monitor,buffer->getBytesNoCopy(),physical) {}
    ~State() { command->release(); scm->release(); modem->release(); }
    IOReturn call(WLANModem::Request &request) {
        return modem->callPlatformFunction(WLANModem::Function,false,&request,owner,nullptr,nullptr);
    }
    Result connect(uint64_t generation) {
        if (port || !generation || generation <= epoch) return Result::Invalid;
        const uint64_t end = nowMS() + DiscoveryTimeout;
        IOReturn r;
        do {
            WLANModem::Request request;
            r = call(request);
            if (r == kIOReturnSuccess) {
                port = request.port; epoch = generation; firmwareReady = msaReady = false;
                break;
            }
            if (r != kIOReturnBusy && r != kIOReturnNotReady) break;
            IOSleep(10);
        } while (nowMS() < end);
        owner->setProperty("WLANModemOpenStatus",uint32_t(r),32);
        if (r != kIOReturnSuccess)
            return r == kIOReturnBusy || r == kIOReturnNotReady ? Result::Timeout : ioResult(r);
        if (!port) return Result::Fault;
        owner->setProperty("WLANQMIServicePort",port,32);
        return Result::Success;
    }
    Result close() {
        if (!port) return Result::Success;
        const uint64_t end = nowMS() + 1000;
        IOReturn r;
        do {
            WLANModem::Request request;
            request.operation = Operation::Close; request.port = port;
            r = call(request);
            if (r == kIOReturnSuccess || r == kIOReturnOffline || r == kIOReturnNotAttached) {
                port = 0; owner->removeProperty("WLANQMIServicePort"); return Result::Success;
            }
            if (r != kIOReturnBusy) return ioResult(r);
            IOSleep(1);
        } while (nowMS() < end);
        return Result::Timeout;
    }
    Result check() {
        if (!port) return Result::NotReady;
        WLANModem::Request request;
        request.operation = Operation::Check; request.port = port;
        return ioResult(call(request));
    }
    Result receive(uint64_t deadline,QMI::Message &message) {
        while (nowMS() < deadline) {
            WLANModem::Request request;
            request.operation = Operation::Receive; request.port = port;
            request.payload = reply; request.size = sizeof(reply);
            const auto r = call(request);
            if (r == kIOReturnSuccess) {
                if (request.size > sizeof(reply)) return Result::Invalid;
                if (request.type == QMI::Indication) {
                    if (request.size) return Result::Invalid;
                    if (request.message == QMI::FirmwareReady) {
                        firmwareReady = true;
                        owner->setProperty("WLANFirmwareReadyIndication",true);
                    }
                    if (request.message == QMI::MSAReadyIndication) {
                        msaReady = true;
                        owner->setProperty("WLANMSAReadyIndication",true);
                    }
                } else if (request.type == QMI::Response) {
                    message = {QMI::Response,0,request.message,reply,request.size};
                } else return Result::Invalid;
                return Result::Success;
            }
            if (r != kIOReturnNotReady && r != kIOReturnBusy) return ioResult(r);
            IOSleep(1);
        }
        return Result::Timeout;
    }
    void recordBoardRequest(const void *payload,size_t size) {
        QMI::Message message{QMI::Request,0,QMI::BoardDownload,static_cast<const uint8_t *>(payload),size};
        QMI::TLVs tlvs(message);
        uint8_t tag; const uint8_t *data; uint16_t bytes;
        while (tlvs.next(tag,data,bytes)) {
            if (tag == 0x11 && bytes == 4) owner->setProperty("WLANBDFTotalBytes",read32(data),32);
            if (tag == 0x12 && bytes == 4) {
                const uint32_t segment = read32(data);
                owner->setProperty("WLANBDFSegment",segment,32);
                if (!segment) {
                    owner->setProperty("WLANMSAReadyBeforeBDF",msaReady);
                    owner->setProperty("WLANBDFAcceptedSegments",boardSegmentsAccepted,32);
                }
            }
            if (tag == 0x13 && bytes >= 2) owner->setProperty("WLANBDFSegmentBytes",uint32_t(read16(data)),32);
            if (tag == 0x14 && bytes == 1) owner->setProperty("WLANBDFFinalSegment",data[0] != 0);
        }
    }
    void recordCapabilities(const QMI::Message &message) {
        QMI::TLVs tlvs(message);
        uint8_t tag; const uint8_t *data; uint16_t bytes;
        while (tlvs.next(tag,data,bytes)) {
            if (tag == 0x10 && bytes == 8) owner->setProperty("WLANChipID",read32(data),32);
            if (tag == 0x11 && bytes == 4) owner->setProperty("WLANBoardID",read32(data),32);
        }
    }
    bool copyFactoryAddress(uint8_t (&address)[6]) const {
        auto *property = modem->copyProperty("WLANFactoryMACAddress");
        auto *data = OSDynamicCast(OSData,property);
        const auto *bytes = data && data->getLength() == sizeof(address) ?
            static_cast<const uint8_t *>(data->getBytesNoCopy()) : nullptr;
        const bool present = bytes && RadioWire::unicast(bytes);
        if (present) memcpy(address,bytes,sizeof(address));
        else memset(address,0,sizeof(address));
        OSSafeReleaseNULL(property);
        return present;
    }
    Result exchange(uint64_t generation,uint16_t id,const void *payload,size_t bytes,QMI::Message &out) {
        if (!port || generation != epoch || bytes > WLANModem::MaxPayload) return Result::NotReady;
        owner->setProperty("WLANLastQMIRequest",uint32_t(id),32);
        owner->removeProperty("WLANLastQMIError");
        if (id == QMI::BoardDownload) recordBoardRequest(payload,bytes);
        const uint64_t timeout = id == QMI::MACAddress ? MACAddressTimeout : QMITimeout;
        const uint64_t end = nowMS() + timeout;
        IOReturn r;
        do {
            WLANModem::Request request;
            request.operation = Operation::Submit; request.port = port; request.message = id;
            request.payload = bytes ? const_cast<void *>(payload) : nullptr;
            request.size = uint32_t(bytes);
            r = call(request);
            if (r == kIOReturnSuccess) break;
            if (r != kIOReturnBusy && r != kIOReturnNotReady) return ioResult(r);
            IOSleep(1);
        } while (nowMS() < end);
        if (r != kIOReturnSuccess) return Result::Timeout;
        // The modem ends optional MAC_ADDR transactions after 3 s. Wait for
        // its completion so the next request cannot inherit a pending reply.
        const uint64_t responseEnd = nowMS() + QMITimeout + 10;
        for (;;) {
            QMI::Message message{};
            const auto result = receive(responseEnd,message);
            if (result != Result::Success) return result;
            if (message.type == QMI::Response) {
                if (message.id != id) return Result::Invalid;
                uint16_t error = 0;
                const auto status = QMI::responseStatus(message,error);
                if (status == Result::Success || status == Result::Fault) {
                    owner->setProperty("WLANLastQMIError",uint32_t(error),32);
                    if (id == QMI::MACAddress) owner->setProperty("WLANFactoryMACQMIError",uint32_t(error),32);
                    if (id == QMI::BoardDownload) {
                        owner->setProperty("WLANBDFResponseError",uint32_t(error),32);
                        if (status == Result::Success)
                            owner->setProperty("WLANBDFAcceptedSegments",++boardSegmentsAccepted,32);
                    }
                }
                if (status == Result::Success && id == QMI::Capabilities) recordCapabilities(message);
                out = message; return Result::Success;
            }
        }
    }
    Result waitIndication(uint64_t generation,uint16_t id) {
        if (!port || generation != epoch) return Result::NotReady;
        const auto end = nowMS() + QMITimeout;
        const bool &seen = id == QMI::FirmwareReady ? firmwareReady : msaReady;
        while (!seen) {
            QMI::Message unused{};
            const auto result = receive(end,unused);
            if (result != Result::Success) return result;
        }
        return Result::Success;
    }
    Result assign(const MSARegion &region,bool wasShared,bool share) {
        if (scmQuarantined) return Result::Fault;
        if (region.address < msaAddress || region.address - msaAddress >= msaBytes ||
            region.size > msaBytes - (region.address - msaAddress)) return Result::Invalid;
        AssignArguments arguments{*this,{region.address,region.size},wasShared,share,region.secure};
        SecureMonitorAction::Request request;
        request.action = AssignArguments::run; request.context = &arguments;
        const auto r = scm->callPlatformFunction(SecureMonitorAction::Function,false,&request,owner,nullptr,nullptr);
        if (r == kIOReturnNotResponding || r == kIOReturnOffline || assignment.quarantined()) scmQuarantined = true;
        if (r != kIOReturnSuccess) return ioResult(r);
        switch (arguments.result) {
        case Baseband::Result::OK: return Result::Success;
        case Baseband::Result::Invalid: return Result::Invalid;
        case Baseband::Result::Busy: return Result::Busy;
        case Baseband::Result::Unsupported: return Result::Unsupported;
        default: return Result::Fault;
        }
    }
    Result shareMSA(uint64_t generation,const MSARegion *regions,unsigned count) {
        if (generation != epoch || count > 2) return Result::Invalid;
        IOSleep(20); // Allow the remote MPU setup from MSA_INFO to finish.
        for (unsigned i = 0; i < count; ++i) {
            // Unless an explicit HLOS-to-HLOS transaction proves otherwise,
            // assume a failed assignment may have granted remote access.
            regionShared[i] = true;
            const auto result = assign(regions[i],false,true);
            if (result != Result::Success) return result;
        }
        return Result::Success;
    }
    Result unshareMSA(uint64_t generation,const MSARegion *regions,unsigned count) {
        if (generation != epoch || count > 2) return Result::Invalid;
        for (unsigned i = count; i; --i) {
            const auto &region = regions[i - 1];
            auto result = regionShared[i - 1] ? assign(region,true,false) : assign(region,false,false);
            if (result != Result::Success && regionShared[i - 1] && !scmQuarantined)
                result = assign(region,false,false);
            if (result != Result::Success) return result;
            regionShared[i - 1] = false;
        }
        return Result::Success;
    }
};

FirmwareClient::FirmwareClient(State *storage) : state(storage) {}
FirmwareClient *FirmwareClient::create(IOService *owner,uint64_t address,uint32_t size) {
    if (!owner || address != 0x95715000 || size != MinimumMSABytes) return nullptr;
    auto *modem = service("QcomBaseband");
    auto *scm = service("QcomSCM");
    auto *command = modem && scm ?
        IOKitMemory::allocateBuffer(IOKitMemory::bufferOptions(false,true),CommandBytes,CommandBytes,0xffffc000) : nullptr;
    if (command) {
        if (command->prepare(kIODirectionInOut) == kIOReturnSuccess) {
            IOByteCount span = 0;
            const auto physical = command->getPhysicalSegment(0,&span,kIOMemoryMapperNone);
            if (physical && span >= CommandBytes && physical <= UINT32_MAX - CommandBytes &&
                !Baseband::overlaps(physical,CommandBytes,address,size)) {
                auto *storage = new State(owner,modem,scm,command,physical,address,size);
                if (storage) {
                    auto *client = new FirmwareClient(storage);
                    if (client) return client;
                    command->complete(kIODirectionInOut);
                    delete storage;
                    return nullptr;
                }
            }
            command->complete(kIODirectionInOut);
        }
        command->release();
    }
    OSSafeReleaseNULL(scm); OSSafeReleaseNULL(modem);
    return nullptr;
}
Result FirmwareClient::bootstrap(const FirmwareConfiguration &configuration,uint64_t epoch) {
    if (!configuration.valid() || configuration.msaAddress != state->msaAddress ||
        configuration.msaBytes != state->msaBytes) return Result::Invalid;
    state->owner->removeProperty("WLANFactoryMACQMIError");
    state->owner->removeProperty("WLANFactoryMACRequestResult");
    state->owner->removeProperty("WLANFactoryMACRequestHasAddress");
    state->owner->setProperty("WLANFirmwareStep","discover-service");
    const auto result = state->connect(epoch);
    if (result != Result::Success) return result;
    state->owner->setProperty("WLANFirmwareStep","wlfw-bootstrap");
    const auto boot = state->firmware.bootstrap(configuration,epoch);
    const auto mac = state->firmware.factoryMACStatus();
    if (mac.attempted) {
        state->owner->setProperty("WLANFactoryMACRequestResult",uint32_t(mac.result),32);
        state->owner->setProperty("WLANFactoryMACRequestHasAddress",mac.addressPresent);
    }
    return boot;
}
bool FirmwareClient::copyFactoryAddress(uint8_t (&address)[6]) const {
    return state->copyFactoryAddress(address);
}
Result FirmwareClient::enable() {
    uint8_t payload[1024]; size_t bytes = 0;
    const auto result = targetConfiguration(payload,sizeof(payload),bytes);
    return result == Result::Success ? state->firmware.configure(payload,bytes) : result;
}
Result FirmwareClient::disable() { return state->firmware.disable(); }
Result FirmwareClient::check() { return state->check(); }
Result FirmwareClient::shutdown() {
    const auto result = state->firmware.shutdown();
    return result == Result::Success ? state->close() : result;
}
Result FirmwareClient::destroy() {
    const auto result = shutdown();
    if (result != Result::Success) return result;
    if (state->scmQuarantined || state->command->complete(kIODirectionInOut) != kIOReturnSuccess) {
        state->scmQuarantined = true; return Result::Fault;
    }
    delete state; state = nullptr; delete this;
    return Result::Success;
}
}
