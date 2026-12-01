// SPDX-License-Identifier: BSD-2-Clause
#include "WLANPlatform.h"
#include "WLANApple80211.h"
#include "WLANDeviceDMA.h"
#include "WLANFirmwareClient.h"
#include "WLANMapper.h"
#include "WLANRadio.h"
#include "WLANRegisterIO.h"
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <sys/random.h>

namespace {
using WLAN::Result;
constexpr uint64_t SagitMSAAddress = 0x95715000;
constexpr uint32_t ReferenceClock = 0x3002;
constexpr uint32_t SNOC = 0x2001, BIMC = 0x2002;
constexpr const char *MapperProperties[] = {"WLANMapperStatus", "WLANMapperFailureStage",
    "WLANMapperFailureStatus", "WLANMapperFailureRegister", "WLANMapperFailureExpected",
    "WLANMapperFailureObserved"};
struct Rail { uint32_t id, microvolts; };
// Mi 6 board supplies in msm8998-xiaomi-sagit.dts, at the minimum of each
// range accepted by the PM8998 RPM catalogue. BT has an independent vote.
constexpr Rail WLANRails[] = {{261,800000},{263,1800000},{273,1304000},{281,3104000}};
uint64_t nowMS() {
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns / 1000000;
}
Result convert(IOReturn status) {
    switch (status) {
    case kIOReturnSuccess: return Result::Success;
    case kIOReturnBadArgument: return Result::Invalid;
    case kIOReturnNotReady: case kIOReturnNotAttached: case kIOReturnNoResources: return Result::NotReady;
    case kIOReturnBusy: return Result::Busy;
    case kIOReturnUnsupported: case kIOReturnNotPermitted: return Result::Unsupported;
    case kIOReturnTimeout: return Result::Timeout;
    default: return Result::Fault;
    }
}
bool unresolved(Result status) { return status == Result::Timeout || status == Result::Fault; }
}

bool WLANPlatformBackend::bind(IOService *client,IOService *device,const WLAN::FirmwareAssets &assets) {
    owner = client; provider = device;
    auto *chosen = IORegistryEntry::fromPath("/chosen",gIODTPlane);
    if (!chosen) return false;
    auto *memory = IORegistryEntry::fromPath("/chosen/memory-map",gIODTPlane);
    auto *msa = OSDynamicCast(OSData,chosen->getProperty("qcom,wlan-msa"));
    auto *reserved = memory ? OSDynamicCast(OSData,memory->getProperty("QcomWLANMSA")) : nullptr;
    if (msa && reserved && msa->getLength() == 16 && msa->isEqualTo(reserved)) {
        const auto *bytes = static_cast<const uint8_t *>(msa->getBytesNoCopy());
        const auto address = WLAN::read64(bytes), size = WLAN::read64(bytes + 8);
        if (address == SagitMSAAddress && size == WLAN::MinimumMSABytes)
            configuration = assets.forMSA(address,uint32_t(size),
                device->getProperty("qcom,snoc-host-cap-8bit-quirk"),
                device->getProperty("qcom,no-msa-ready-indicator"));
    }
    OSSafeReleaseNULL(memory);
    chosen->release();
    if (!configuration.valid()) return false;
    // Keep the private address for this controller across Wi-Fi power cycles.
    read_random(stationAddresses.local,sizeof(stationAddresses.local));
    stationAddresses.local[0] = (stationAddresses.local[0] & 0xfc) | 0x02;
    return true;
}

void WLANPlatformBackend::unbind() {
    OSSafeReleaseNULL(rpm);
    owner = provider = nullptr;
}

Result WLANPlatformBackend::vote(ClockController::Operation operation,uint32_t id,uint64_t &value,unsigned set) {
    using namespace ClockController;
    if (!rpm) {
        auto *matching = IOService::serviceMatching("QcomRPM");
        rpm = matching ? IOService::waitForMatchingService(matching,1000000000ULL) : nullptr;
        OSSafeReleaseNULL(matching);
        if (!rpm) return Result::NotReady;
        auto *controller = rpm->getProvider();
        if (!controller || controller->getProvider() != provider->getProvider()) {
            OSSafeReleaseNULL(rpm); return Result::Invalid;
        }
    }
    const uint32_t consumer = operation == GetRate ? 0 : WLANConsumer;
    auto request = targeted(RPM,operation,id,value,consumer,set);
    const auto result = rpm->callPlatformFunction(Function,false,&request.request,nullptr,nullptr,nullptr);
    if (!valid(request.request) || request.request.operation != operation || request.request.id != id ||
        request.consumer != consumer || request.controller != RPM || request.flags != set) return Result::Fault;
    value = request.request.value;
    return convert(result);
}

Result WLANPlatformBackend::setRails(bool enable) {
    constexpr unsigned count = sizeof(WLANRails) / sizeof(WLANRails[0]);
    for (unsigned n = 0; n < count; ++n) {
        const unsigned i = enable ? n : count - 1 - n;
        const uint32_t bit = 1U << i;
        if (bool(rails & bit) == enable) continue;
        uint64_t value = enable ? WLANRails[i].microvolts : 0;
        const auto result = vote(ClockController::SetVoltage,WLANRails[i].id,value);
        if (result == Result::Success || (enable && unresolved(result))) {
            if (enable) rails |= bit;
            else rails &= ~bit;
        }
        if (result != Result::Success) return result;
        if (enable && value < WLANRails[i].microvolts) return Result::Fault;
    }
    return Result::Success;
}

Result WLANPlatformBackend::setReferenceClock(bool enable) {
    for (unsigned n = 0; n < 2; ++n) {
        const unsigned set = enable ? n : 1 - n;
        const uint32_t bit = 1U << set;
        if (bool(clockSets & bit) == enable) continue;
        uint64_t value = enable;
        const auto result = vote(ClockController::SetWLANClockVote,ReferenceClock,value,set);
        if (result == Result::Success || (enable && unresolved(result))) {
            if (enable) clockSets |= bit;
            else clockSets &= ~bit;
        }
        if (result != Result::Success) return result;
        if (enable && value != 1) return Result::Fault;
    }
    return Result::Success;
}

Result WLANPlatformBackend::verifyInterconnect() {
    // WLAN on this SoC uses the inherited SNOC/BIMC floor. The RPM provider
    // must confirm that both active-set votes were actually acknowledged.
    constexpr uint32_t clocks[] = {SNOC,BIMC};
    for (const auto id : clocks) {
        uint64_t rate = 0;
        const auto r = vote(ClockController::GetRate,id,rate);
        if (r != Result::Success) return r;
        if (!rate) return Result::NotReady;
    }
    return Result::Success;
}

Result WLANPlatformBackend::isolate(void *context,uint64_t epoch) {
    auto &state = *static_cast<WLANPlatformBackend *>(context);
    if (!state.mapper || !epoch) return Result::NotReady;
    if (state.isolatedEpoch == epoch) return Result::Success;
    const auto result = state.mapper->isolate(epoch);
    if (result != Result::Success) state.publishMapperState();
    if (result == Result::Success) state.isolatedEpoch = epoch;
    return result;
}

bool WLANPlatformBackend::accessible(void *context) {
    return static_cast<WLANPlatformBackend *>(context)->access;
}

void WLANPlatformBackend::publishMapperState() {
    for (const auto *key : MapperProperties) {
        if (auto *value = provider->copyProperty(key)) {
            owner->setProperty(key,value);
            value->release();
        } else owner->removeProperty(key);
    }
}

void WLANPlatformBackend::publishRadioDiagnostics(const WLAN::Radio *observed) {
    using namespace WLAN;
    const auto publishNumber = [this](const char *key,bool present,uint32_t value) {
        if (present) owner->setProperty(key,value,32);
        else owner->removeProperty(key);
    };
    const auto *failedAt = observed ? observed->failureStageName() : nullptr;
    if (failedAt) owner->setProperty("WLANRadioFailureStage",failedAt);
    else owner->removeProperty("WLANRadioFailureStage");
    publishNumber("WLANRadioError",failedAt != nullptr,observed ? uint32_t(observed->bootError()) : 0);

    const Radio::WMIDiagnostics empty{};
    const auto &wmi = observed ? observed->wmiDiagnostics() : empty;
    const auto *caps = observed ? observed->regulatoryCapabilities() : nullptr;
    owner->setProperty("WLANWMIServiceReady",wmi.serviceReadyReceived);
    owner->setProperty("WLANWMIReady",wmi.readyReceived);
    publishNumber("WLANWMIReadyStatus",wmi.readyStatusValid,wmi.readyStatus);
    if (wmi.readyStatusValid) owner->setProperty("WLANWMIReadyAddressValid",wmi.readyAddressValid);
    else owner->removeProperty("WLANWMIReadyAddressValid");
    static constexpr const char *sources[] = {"none","factory","firmware","locally-administered"};
    owner->setProperty("WLANStationAddressSource",sources[unsigned(wmi.stationAddressSource)]);
    publishNumber("WLANHTCAdvertisedCredits",wmi.advertisedCredits != 0,wmi.advertisedCredits);
    publishNumber("WLANHTCCreditLimit",wmi.creditLimit != 0,wmi.creditLimit);
    publishNumber("WLANHTCCreditSize",wmi.creditSize != 0,wmi.creditSize);
    publishNumber("WLANHTCControlCreditsReturned",wmi.creditLimit != 0,wmi.controlCreditsReturned);
    publishNumber("WLANWMITxCommand",wmi.txCommand != 0,wmi.txCommand);
    publishNumber("WLANWMITxBytes",wmi.txCommand != 0,wmi.txBytes);
    publishNumber("WLANWMITxCreditsNeeded",wmi.txCommand != 0,wmi.txCreditsNeeded);
    publishNumber("WLANWMITxCreditsAvailable",wmi.txCommand != 0,wmi.txCreditsAvailable);
    publishNumber("WLANWMITxInFlight",wmi.txCommand != 0,wmi.txInFlight);
    if (wmi.failureTimeMS) owner->setProperty("WLANRadioFailureTimeMS",wmi.failureTimeMS,64);
    else owner->removeProperty("WLANRadioFailureTimeMS");
    if (wmi.readyTimeMS) owner->setProperty("WLANRadioReadyTimeMS",wmi.readyTimeMS,64);
    else owner->removeProperty("WLANRadioReadyTimeMS");
    publishNumber("WLANHTTMajor",wmi.httMajor != 0,wmi.httMajor);
    publishNumber("WLANHTTMinor",wmi.httMajor != 0,wmi.httMinor);
    if (caps) owner->setProperty("WLANHTTFullRXReorder",wmi.fullRXReorder);
    else owner->removeProperty("WLANHTTFullRXReorder");
    owner->setProperty("WLANHTTDataReady",observed && observed->dataReady());
    publishNumber("WLANWMIRegDomain",caps != nullptr,caps ? caps->eepromDomain : 0);
    publishNumber("WLANWMIRegDomainExt",caps != nullptr,caps ? caps->eepromDomainExt : 0);
    // OSNumber preserves the signed firmware words as 32-bit values.
    publishNumber("WLANWMIHwMinTxPower",caps != nullptr,caps ? uint32_t(caps->minTxPower) : 0);
    publishNumber("WLANWMIHwMaxTxPower",caps != nullptr,caps ? uint32_t(caps->maxTxPower) : 0);

    static constexpr const char *scanNames[] = {"idle", "starting", "running", "complete", "failed"};
    static_assert(sizeof(scanNames) / sizeof(scanNames[0]) == unsigned(RadioScanState::Failed) + 1);
    const auto scan = observed ? observed->scanState() : RadioScanState::Idle;
    const bool finished = scan == RadioScanState::Complete || scan == RadioScanState::Failed;
    publishNumber("WLANWMIScanID",wmi.scanID != 0,wmi.scanID);
    publishNumber("WLANWMIScanEvents",wmi.scanID != 0,wmi.scanEvents);
    publishNumber("WLANWMIScanReason",(wmi.scanEvents & RadioWire::ScanTerminalEvents) != 0,wmi.scanReason);
    publishNumber("WLANWMIScanBeaconCount",finished,wmi.beaconCount);
    publishNumber("WLANWMIScanProbeResponseCount",finished,wmi.probeResponseCount);
    publishNumber("WLANWMIScanBSSCount",finished,observed ? observed->resultCount() : 0);
    owner->setProperty("WLANWMIScanState",scanNames[unsigned(scan)]);
    owner->setProperty("WLANRadioBootStage",observed ? observed->bootStageName() : "off");
}

Result WLANPlatformBackend::acquire(WLAN::Resource resource,uint64_t epoch) {
    if (resource == WLAN::Power) {
        owner->removeProperty("WLANReleaseStage");
        owner->removeProperty("WLANReleaseResult");
        owner->removeProperty("WLANReleaseStep");
    }
    owner->setProperty("WLANStartStage",uint32_t(resource),32);
    owner->removeProperty("WLANStartResult");
    const auto result = acquireResource(resource,epoch);
    owner->setProperty("WLANStartResult",uint32_t(result),32);
    return result;
}

Result WLANPlatformBackend::acquireResource(WLAN::Resource resource,uint64_t epoch) {
    using namespace WLAN;
    switch (resource) {
    case Power:
        if (!configuration.valid() || !provider || provider->getDeviceMemoryCount() != 2) return Result::NotReady;
        return setRails(true);
    case Clock: return setReferenceClock(true);
    case Interconnect: return verifyInterconnect();
    case DMA: {
        for (const auto *key : MapperProperties) provider->removeProperty(key);
        const auto result = WLANMapper::create(provider,mapper);
        publishMapperState();
        if (result != Result::Success) return result;
        dma = DeviceDMA::create(mapper,isolate,this);
        return dma ? dma->prepare() : Result::NotReady;
    }
    case Firmware: {
        publishRadioDiagnostics(nullptr);
        const char *const diagnostics[] = {
            "WLANLastQMIRequest", "WLANLastQMIError", "WLANModemOpenStatus",
            "WLANChipID", "WLANBoardID", "WLANBDFTotalBytes", "WLANBDFSegment",
            "WLANBDFSegmentBytes", "WLANBDFFinalSegment", "WLANBDFResponseError",
            "WLANBDFAcceptedSegments", "WLANMSAReadyBeforeBDF",
        };
        for (const char *property : diagnostics) owner->removeProperty(property);
        owner->setProperty("WLANMSAReadyIndication",false);
        owner->setProperty("WLANFirmwareReadyIndication",false);
        owner->setProperty("WLANFirmwareStep","create-client");
        firmware = FirmwareClient::create(owner,configuration.msaAddress,configuration.msaBytes);
        if (!firmware) return Result::NotReady;
        return firmware->bootstrap(configuration,epoch);
    }
    case CopyEngines: {
        auto *map = provider->mapDeviceMemoryWithIndex(0,kIOMapInhibitCache);
        if (!map) return Result::NotReady;
        registers = new RegisterIO(map,this,accessible,isolate);
        map->release();
        if (!registers || !registers->valid()) return Result::NotReady;
        firmware->copyFactoryAddress(stationAddresses.factory);
        radio = Radio::create(*registers,*dma,stationAddresses);
        if (!radio) return Result::NotReady;
        firmwareEnableAttempted = true;
        const auto result = firmware->enable();
        if (result != Result::Success) return result;
        access = true; radioStarted = true;
        const auto started = radio->start(epoch);
        publishRadioDiagnostics(radio);
        return started;
    }
    }
    return Result::Invalid;
}

Result WLANPlatformBackend::release(WLAN::Resource resource,uint64_t epoch) {
    owner->setProperty("WLANReleaseStage",uint32_t(resource),32);
    owner->removeProperty("WLANReleaseResult");
    owner->removeProperty("WLANReleaseStep");
    const auto result = releaseResource(resource,epoch);
    owner->setProperty("WLANReleaseResult",uint32_t(result),32);
    return result;
}

Result WLANPlatformBackend::releaseResource(WLAN::Resource resource,uint64_t epoch) {
    using namespace WLAN;
    switch (resource) {
    case CopyEngines:
        if (firmwareEnableAttempted) {
            owner->setProperty("WLANReleaseStep","mission-mode-off");
            const auto disabled = firmware->disable();
            if (disabled != Result::Success) {
                // Faulting the two stream IDs only inhibits further host DMA.
                // Preserve CE, firmware, DMA storage and rails without OFF.
                isolate(this,epoch);
                return disabled;
            }
            firmwareEnableAttempted = false;
        }
        if (radio && radioStarted) {
            owner->setProperty("WLANReleaseStep","mapper-isolate");
            const auto isolated = isolate(this,epoch);
            if (isolated != Result::Success) return isolated;
            owner->setProperty("WLANReleaseStep","radio-stop");
            const auto stopped = radio->stop(epoch);
            if (stopped != Result::Success) return stopped;
            radioStarted = false;
        }
        if (radio) {
            owner->setProperty("WLANReleaseStep","radio-destroy");
            const auto result = radio->destroy();
            if (result != Result::Success) return result;
            radio = nullptr;
        }
        access = false;
        association = {};
        delete registers; registers = nullptr;
        return Result::Success;
    case Firmware:
        if (firmware) {
            owner->setProperty("WLANReleaseStep","firmware-destroy");
            const auto result = firmware->destroy();
            if (result != Result::Success) return result;
            firmware = nullptr;
        }
        return Result::Success;
    case DMA:
        if (mapper) {
            owner->setProperty("WLANReleaseStep","mapper-isolate");
            const auto result = isolate(this,epoch);
            if (result != Result::Success) return result;
        }
        if (dma) {
            owner->setProperty("WLANReleaseStep","dma-destroy");
            const auto result = dma->destroy();
            if (result != Result::Success) return result;
            dma = nullptr;
        }
        if (mapper) {
            owner->setProperty("WLANReleaseStep","mapper-retire");
            const auto result = mapper->shutdown(epoch);
            if (result != Result::Success) publishMapperState();
            if (result != Result::Success) return result;
            OSSafeReleaseNULL(mapper);
        }
        return Result::Success;
    case Interconnect: return Result::Success; // Shared firmware baseline vote.
    case Clock: return setReferenceClock(false);
    case Power: return setRails(false);
    }
    return Result::Invalid;
}

bool WLANPlatformBackend::uncertain(WLAN::Resource resource,uint64_t) const {
    using namespace WLAN;
    switch (resource) {
    case Power: return rails != 0;
    case Clock: return clockSets != 0;
    case Interconnect: return false;
    case DMA: return mapper || dma;
    case Firmware: return firmware;
    case CopyEngines: return registers || radio;
    }
    return false;
}

bool WLANPlatformBackend::ready() const { return radio && radio->ready(); }
const uint8_t *WLANPlatformBackend::nativeMAC() const {
    return radio && radio->dataReady() ? radio->macAddress() : nullptr;
}
void WLANPlatformBackend::setReceiveHandler(void *context,void (*handler)(void *,const void *,size_t)) {
    if (radio) radio->setReceiveHandler(context,handler);
}

Result WLANPlatformBackend::poll(uint64_t epoch) {
    if (!radio || !firmware) return Result::NotReady;
    const auto now = nowMS();
    if (now >= nextFirmwareCheck) {
        nextFirmwareCheck = now + 200;
        const auto result = firmware->check();
        if (result != Result::Success && result != Result::Busy) {
            isolate(this,epoch); access = false;
            return Result::Fault;
        }
    }
    const auto boot = radio->bootStage();
    const auto scan = radio->scanState();
    const auto revision = radio->wmiDiagnostics().revision;
    const auto result = radio->poll(epoch,now);
    if (boot != radio->bootStage() || scan != radio->scanState() || revision != radio->wmiDiagnostics().revision)
        publishRadioDiagnostics(radio);
    if (result != Result::Success && result != Result::Busy && result != Result::NotReady)
        isolate(this,epoch);
    return result;
}

Result WLANPlatformBackend::join(const WLAN::RadioAssociationRequest &target) {
    if (target.ssidLength > sizeof(target.ssid)) return Result::Invalid;
    const auto result = radio->associate(target,nowMS());
    if (result == Result::Success) {
        association = {};
        association.frequency = target.frequency;
        association.ssidLength = target.ssidLength;
        memcpy(association.bssid,target.bssid,sizeof(association.bssid));
        memcpy(association.ssid,target.ssid,association.ssidLength);
    }
    return result;
}

Result WLANPlatformBackend::request(uint32_t selector,const void *input,void *output) {
    using namespace WLAN;
    if (selector == GetLinkStatus) {
        if (!output) return Result::Invalid;
        auto &status = *static_cast<LinkStatus *>(output);
        status = {};
        if (!radio) return Result::Success;
        const auto state = radio->linkState();
        switch (state) {
        case RadioLinkState::Down: return Result::Success;
        case RadioLinkState::Failed: status.state = LinkState::Failed; break;
        case RadioLinkState::Associating: status.state = LinkState::Joining; break;
        case RadioLinkState::Associated: status.state = LinkState::Securing; break;
        case RadioLinkState::Authorized: status.state = LinkState::Associated; break;
        }
        status.frequency = association.frequency;
        status.ssidLength = association.ssidLength;
        memcpy(status.bssid,association.bssid,sizeof(status.bssid));
        memcpy(status.ssid,association.ssid,status.ssidLength);
        return Result::Success;
    }
    if (!radio || !radio->ready()) return Result::NotReady;
    switch (selector) {
    case StartScan: {
        if (!input || !output || scanGeneration == UINT64_MAX) return Result::Invalid;
        const auto &request = *static_cast<const ScanRequest *>(input);
        if (request.channelCount > ScanChannelLimit || request.ssidLength > SSIDLimit ||
            request.passive > 1 || request.reserved) return Result::Invalid;
        RadioScanRequest scan{};
        static_assert(sizeof(scan.ssid) == sizeof(request.ssid));
        scan.channelCount = request.channelCount; scan.ssidLength = request.ssidLength; scan.passive = request.passive;
        memcpy(scan.frequencies,request.frequencies,request.channelCount * sizeof(request.frequencies[0]));
        memcpy(scan.ssid,request.ssid,request.ssidLength);
        const auto result = radio->scan(scan,nowMS());
        if (result == Result::Success) {
            static_cast<ScanToken *>(output)->generation = ++scanGeneration;
            publishRadioDiagnostics(radio);
        }
        return result;
    }
    case GetScanStatus: {
        if (!input || !output) return Result::Invalid;
        if (!scanGeneration || static_cast<const ScanToken *>(input)->generation != scanGeneration) return Result::NotReady;
        auto &status = *static_cast<ScanStatus *>(output);
        status.count = radio->resultCount();
        switch (radio->scanState()) {
        case RadioScanState::Idle: status.state = ScanState::Idle; break;
        case RadioScanState::Starting: status.state = ScanState::Starting; break;
        case RadioScanState::Running: status.state = ScanState::Running; break;
        case RadioScanState::Complete: status.state = ScanState::Complete; break;
        case RadioScanState::Failed: status.state = ScanState::Failed; break;
        }
        return Result::Success;
    }
    case GetScanResult: {
        if (!input || !output) return Result::Invalid;
        const auto &index = *static_cast<const ScanIndex *>(input);
        if (index.reserved) return Result::Invalid;
        if (!scanGeneration || index.generation != scanGeneration) return Result::NotReady;
        const auto *record = radio->result(index.index);
        if (!record) return Result::NotReady;
        if (record->ssidLength > SSIDLimit || record->ieLength > ScanIELimit) return Result::Fault;
        auto &result = *static_cast<ScanResult *>(output);
        result = {};
        result.tsf = record->tsf; result.frequency = record->frequency; result.rssi = record->rssi;
        result.capability = record->capability; result.beaconInterval = record->beaconInterval;
        result.ieLength = record->ieLength; result.ssidLength = record->ssidLength;
        memcpy(result.bssid,record->bssid,sizeof(result.bssid));
        memcpy(result.ssid,record->ssid,result.ssidLength);
        memcpy(result.ies,record->ies,result.ieLength);
        return Result::Success;
    }
    case NativeAssociate:
        return input ? join(*static_cast<const RadioAssociationRequest *>(input)) : Result::Invalid;
    case JoinNetwork: {
        if (!input) return Result::Invalid;
        const auto &index = *static_cast<const ScanIndex *>(input);
        if (index.reserved || !scanGeneration || index.generation != scanGeneration) return Result::Invalid;
        const auto *record = radio->result(index.index);
        if (!record) return Result::NotReady;
        if (record->capability & 0x10) return Result::Unsupported;
        RadioAssociationRequest target{};
        memcpy(target.bssid,record->bssid,sizeof(target.bssid));
        target.ssidLength = record->ssidLength;
        if (target.ssidLength > sizeof(target.ssid)) return Result::Fault;
        memcpy(target.ssid,record->ssid,target.ssidLength);
        target.frequency = record->frequency;
        return join(target);
    }
    case LeaveNetwork: return radio->disassociate(nowMS(),true);
    case NativeInstallKey:
        return input ? radio->installKey(*static_cast<const RadioKey *>(input)) : Result::Invalid;
    case NativeAuthorize: return radio->authorize();
    case NativeGetChannels: {
        if (!output) return Result::Invalid;
        auto &channels = *static_cast<NativeChannels *>(output);
        channels = {};
        channels.count = radio->supportedChannelCount();
        if (channels.count > ScanChannelLimit) return Result::Fault;
        for (unsigned i = 0; i < channels.count; ++i) channels.frequencies[i] = radio->supportedFrequency(i);
        return Result::Success;
    }
    case NativeTransmit: {
        if (!input) return Result::Invalid;
        const auto &frame = *static_cast<const NativeFrame *>(input);
        return radio->sendEthernet(frame.bytes,frame.length);
    }
    default: return Result::Unsupported;
    }
}
