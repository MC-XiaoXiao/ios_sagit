// SPDX-License-Identifier: BSD-2-Clause
#include "WLANApple80211.h"
#include "WLANAssociation.h"
#include "QcomWLAN.h"
#include <libkern/libkern.h>
#include <mach/kmod.h>
#include <net/net_kev.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_media.h>
#include <net/if_var.h>
#include <sys/kauth.h>
extern "C" {
#include <net/bpf.h>
#include <sys/kern_event.h>
int memset_s(void *, size_t, int, size_t);
extern kmod_info_t KMOD_INFO_NAME;
}
#include <sys/sockio.h>
#include <sys/systm.h>

#define super IOEthernetController
OSDefineMetaClassAndStructors(WLANApple80211, super);

class WLANEthernetInterface final : public IOEthernetInterface {
    OSDeclareDefaultStructors(WLANEthernetInterface);

public:
    IOReturn attachToDataLinkLayer(IOOptionBits options, void *parameter) override;
    void detachFromDataLinkLayer(IOOptionBits options, void *parameter) override;
    SInt32 performCommand(IONetworkController *controller, unsigned long command, void *ifp, void *data) override;
};
OSDefineMetaClassAndStructors(WLANEthernetInterface, IOEthernetInterface);

namespace {
// iOS 18.7.10 IO80211.framework uses this 40-byte envelope in its BSD
// compatibility path. The pointed-to payload stays in the calling task.
struct AppleRequest {
    char interfaceName[IFNAMSIZ];
    uint32_t type;
    int32_t value;
    uint32_t length;
    uint32_t padding;
    user_addr_t data;
};
static_assert(sizeof(AppleRequest) == 40 && offsetof(AppleRequest, data) == 32);
constexpr unsigned long AppleSet = _IOW('i', 200, AppleRequest);
constexpr unsigned long AppleGet = _IOWR('i', 201, AppleRequest);
constexpr size_t ScanRequestBytes = 0x1598, ScanUUIDOffset = 0x154c;
constexpr size_t ScanResultBytes = 0x8d8, ResultUUIDOffset = 0x88c;
constexpr size_t AssociateBytes = 0x384;
constexpr uint32_t LinkChangedEvent = 4, AssociationEvent = 9, ScanDoneEvent = 10;
constexpr size_t MaxEthernetFrame = ETHER_HDR_LEN + ETHERMTU + 4;
constexpr UInt32 LinkValid = IFM_AVALID, LinkActive = IFM_ACTIVE;

enum : uint32_t {
    GetSSID = 1, GetChannel = 4, GetBSSID = 9, Scan = 10, ScanResult = 11,
    CardCapabilities = 12, GetState = 13, GetOperationMode = 15,
    Power = 19, Associate = 20, AssociateResult = 21, Disassociate = 22,
    SupportedChannels = 27, DriverVersion = 43, CurrentNetwork = 103, HardwareChannels = 254
};

// 22H374 IO80211DriverKit copies the version text without its private
// version-data header or NUL and reports the number of bytes copied.
constexpr size_t driverVersionBytes(const char *version, size_t versionCapacity, size_t requestCapacity) {
    size_t bytes = 0;
    while (bytes < versionCapacity && bytes < requestCapacity && version[bytes]) ++bytes;
    return bytes;
}
static_assert(driverVersionBytes("1.0.0", 6, 256) == 5);
static_assert(driverVersionBytes("1.0.0", 6, 3) == 3);
static_assert(driverVersionBytes("1.0.0", 6, 0) == 0);
static_assert(driverVersionBytes("1.0.0", 4, 256) == 4);

struct AppleChannel { uint32_t version, channel, flags; };

AppleChannel appleChannel(uint16_t frequency) {
    const uint32_t channel = frequency == 2484 ? 14u : frequency < 2500 ?
        (frequency - 2407u) / 5u : (frequency - 5000u) / 5u;
    return {1, channel, frequency < 2500 ? 0xau : 0x12u};
}

int bsdError(IOReturn status) {
    switch (status) {
    case kIOReturnSuccess: return 0;
    case kIOReturnBadArgument: return EINVAL;
    case kIOReturnBusy: return EBUSY;
    case kIOReturnNotReady: return EAGAIN;
    case kIOReturnNotFound: return ENOENT;
    case kIOReturnNotAttached: return ENODEV;
    case kIOReturnNoMemory: return ENOMEM;
    case kIOReturnTimeout: return ETIMEDOUT;
    case kIOReturnUnsupported: return EOPNOTSUPP;
    default: return EIO;
    }
}

int reply(AppleRequest &request, const void *data, size_t bytes) {
    if (!request.data || request.length < bytes) return EINVAL;
    if (const auto error = copyout(data, request.data, bytes)) return error;
    request.length = uint32_t(bytes);
    return 0;
}

int replyNetwork(AppleRequest &request, const WLAN::ScanResult &entry, const char *uuid) {
    if (entry.ssidLength > WLAN::SSIDLimit || entry.ieLength > WLAN::ScanIELimit || !entry.frequency) return EIO;
    const auto channel = appleChannel(entry.frequency);
    uint8_t result[ScanResultBytes]{};
    WLAN::write32(result, 1);
    memcpy(result + 4, &channel, sizeof(channel));
    WLAN::write16(result + 0x16, uint16_t(entry.rssi));
    WLAN::write16(result + 0x18, entry.beaconInterval);
    WLAN::write16(result + 0x1a, entry.capability);
    memcpy(result + 0x1c, entry.bssid, sizeof(entry.bssid));
    result[0x60] = entry.ssidLength;
    memcpy(result + 0x61, entry.ssid, entry.ssidLength);
    WLAN::write16(result + 0x8a, entry.ieLength);
    memcpy(result + 0x8c, entry.ies, entry.ieLength);
    if (uuid) memcpy(result + ResultUUIDOffset, uuid, 64);
    return reply(request, result, sizeof(result));
}
}

WLANApple80211 *WLANApple80211::publish(QcomWLAN *provider, const uint8_t *mac) {
    if (!provider || !mac || (mac[0] & 1)) return nullptr;
    auto *service = new WLANApple80211;
    if (!service) return nullptr;
    if (!service->init() || !(service->lock = IOLockAlloc()) || !(service->controlLock = IOLockAlloc())) {
        service->release();
        return nullptr;
    }
    service->controller = provider;
    memcpy(service->macAddress.bytes, mac, ETHER_ADDR_LEN);
    provider->retain();
    if (!service->attach(provider)) {
        service->release();
        return nullptr;
    }
    if (!service->start(provider)) {
        service->detach(provider);
        service->release();
        return nullptr;
    }
    service->setLinkStatus(LinkValid);
    if (!service->attachInterface(&service->network, false)) {
        service->unpublish();
        service->release();
        return nullptr;
    }
    return service;
}

IONetworkInterface *WLANApple80211::createInterface() {
    auto *net = new WLANEthernetInterface;
    if (net && (!net->init(this) || !net->setInterfaceSubType(IFNET_SUBFAMILY_WIFI) ||
                !net->setProperty("IOBuiltin", true))) {
        net->release();
        net = nullptr;
    }
    return net;
}

IOReturn WLANApple80211::getHardwareAddress(IOEthernetAddress *address) {
    if (!address) return kIOReturnBadArgument;
    *address = macAddress;
    return kIOReturnSuccess;
}

IOReturn WLANApple80211::enable(IONetworkInterface *) { return kIOReturnSuccess; }
IOReturn WLANApple80211::disable(IONetworkInterface *) { return kIOReturnSuccess; }

// Firmware already receives station BSS multicast and broadcast frames.
IOReturn WLANApple80211::setMulticastMode(bool) { return kIOReturnSuccess; }
IOReturn WLANApple80211::setMulticastList(IOEthernetAddress *, UInt32) { return kIOReturnSuccess; }

void WLANApple80211::registerService(IOOptionBits options) {
    IOLockLock(lock);
    auto *net = network;
    if (net) net->retain();
    IOLockUnlock(lock);
    super::registerService(options);
    if (net) {
        net->registerService(options);
        net->release();
    }
}

IOReturn WLANEthernetInterface::attachToDataLinkLayer(IOOptionBits options, void *parameter) {
    const auto result = IOEthernetInterface::attachToDataLinkLayer(options, parameter);
    if (result != kIOReturnSuccess) return result;
    auto *current = getIfnet();
    char name[IFNAMSIZ]{};
    snprintf(name, sizeof(name), "%s%u", ifnet_name(current), ifnet_unit(current));
    if (!setProperty("IOInterfaceName", name) || !setProperty("IO80211InterfaceRole", "Infrastructure")) {
        IOEthernetInterface::detachFromDataLinkLayer(options, parameter);
        return kIOReturnNoMemory;
    }
    if (!static_cast<WLANApple80211 *>(getController())->networkAttached(current)) {
        IOEthernetInterface::detachFromDataLinkLayer(options, parameter);
        return kIOReturnNotAttached;
    }
    return result;
}

void WLANEthernetInterface::detachFromDataLinkLayer(IOOptionBits options, void *parameter) {
    static_cast<WLANApple80211 *>(getController())->networkDetached(getIfnet());
    IOEthernetInterface::detachFromDataLinkLayer(options, parameter);
}

SInt32 WLANEthernetInterface::performCommand(IONetworkController *controller, unsigned long command, void *ifp, void *data) {
    if (command == AppleSet || command == AppleGet || command == SIOCGIFMEDIA)
        return static_cast<WLANApple80211 *>(controller)->ioctl(command, data);
    return IOEthernetInterface::performCommand(controller, command, ifp, data);
}

bool WLANApple80211::networkAttached(ifnet_t current) {
    if (ifnet_reference(current)) return false;
    IOLockLock(lock);
    const bool accept = !removing && !interface;
    if (accept) interface = current;
    IOLockUnlock(lock);
    if (!accept) ifnet_release(current);
    return accept;
}

bool WLANApple80211::networkReady() {
    IOLockLock(lock);
    const bool ready = interface != nullptr;
    IOLockUnlock(lock);
    return ready;
}

void WLANApple80211::networkDetached(ifnet_t current) {
    IOLockLock(lock);
    const bool owned = interface && interface == current;
    if (owned) interface = nullptr;
    IOLockUnlock(lock);
    if (owned) ifnet_release(current);
}

ifnet_t WLANApple80211::copyInterface() {
    IOLockLock(lock);
    auto *current = interface;
    if (current && ifnet_reference(current)) current = nullptr;
    IOLockUnlock(lock);
    return current;
}

void WLANApple80211::detachNetwork() {
    if (!lock) return;
    IOLockLock(lock);
    removing = true;
    auto *old = network;
    auto *current = interface;
    network = nullptr;
    interface = nullptr;
    scanToken = {};
    selectedNetwork = {};
    IOLockUnlock(lock);
    if (current) ifnet_release(current);
    if (old) {
        detachInterface(old, false);
        old->release();
    }
}

void WLANApple80211::unpublish() {
    detachNetwork();
    terminate();
}

void WLANApple80211::stop(IOService *provider) {
    detachNetwork();
    super::stop(provider);
}

void WLANApple80211::free() {
    if (controlLock) IOLockFree(controlLock);
    if (lock) IOLockFree(lock);
    OSSafeReleaseNULL(controller);
    super::free();
}

UInt32 WLANApple80211::outputPacket(mbuf_t packet, void *) {
    char bytes[MaxEthernetFrame];
    int error = 0;
    while (packet) {
        auto *next = mbuf_nextpkt(packet);
        const size_t length = mbuf_pkthdr_len(packet);
        if (length < ETHER_HDR_LEN || length > sizeof(bytes)) error = EMSGSIZE;
        else if (!error) {
            error = mbuf_copydata(packet, 0, length, bytes);
            if (!error) {
                const WLAN::NativeFrame tx{bytes, length};
                error = bsdError(controller->radioRequest(WLAN::NativeTransmit, &tx, nullptr));
            }
        }
        mbuf_freem(packet);
        packet = next;
    }
    return error;
}

void WLANApple80211::receive(const void *bytes, size_t length) {
    if (!bytes || length < ETHER_HDR_LEN || length > MaxEthernetFrame) return;
    auto *current = copyInterface();
    if (!current) return;
    mbuf_t packet = nullptr;
    if (!mbuf_allocpacket(MBUF_DONTWAIT, length, nullptr, &packet)) {
        if (!mbuf_copyback(packet, 0, length, bytes, MBUF_DONTWAIT)) {
            mbuf_pkthdr_setheader(packet, mbuf_data(packet));
            mbuf_pkthdr_setrcvif(packet, current);
            bpf_tap_in(current, DLT_EN10MB, packet, nullptr, 0);
            mbuf_adj(packet, ETHER_HDR_LEN);
            ifnet_stat_increment_param stats{};
            stats.bytes_in = uint32_t(length);
            stats.packets_in = 1;
            ifnet_input(current, packet, &stats);
        } else mbuf_freem(packet);
    }
    ifnet_release(current);
}

void WLANApple80211::postEvent(uint32_t code, const void *payload, size_t size) {
    auto *current = copyInterface();
    if (!current) return;
    // 22H374 Apple80211 event consumer reads the full interface name
    // immediately after the 24-byte kern_event_msg header.
    char name[IFNAMSIZ]{};
    snprintf(name, sizeof(name), "%s%u", ifnet_name(current), ifnet_unit(current));
    kev_msg event{};
    event.vendor_code = KEV_VENDOR_APPLE;
    event.kev_class = KEV_IEEE80211_CLASS;
    event.kev_subclass = 1;
    event.event_code = code;
    event.dv[0].data_ptr = name;
    event.dv[0].data_length = sizeof(name);
    if (payload && size) {
        event.dv[1].data_ptr = const_cast<void *>(payload);
        event.dv[1].data_length = uint32_t(size);
    }
    kev_post_msg(&event);
    ifnet_release(current);
}

void WLANApple80211::publishLinkState(bool up) {
    setLinkStatus(LinkValid | (up ? LinkActive : 0));
}

void WLANApple80211::refresh() {
    if (!IOLockTryLock(controlLock)) return;
    IOLockLock(lock);
    const auto token = scanToken;
    IOLockUnlock(lock);

    if (token.generation) {
        WLAN::ScanStatus status{};
        const auto result = controller->radioRequest(WLAN::GetScanStatus, &token, &status);
        if (result == kIOReturnSuccess && (status.state == WLAN::ScanState::Complete || status.state == WLAN::ScanState::Failed)) {
            IOLockLock(lock);
            const bool changed = scanToken.generation == token.generation && scanState != status.state;
            if (changed) scanState = status.state;
            IOLockUnlock(lock);
            if (changed) {
                // WCLScanManager::sendScanCompleteEvent in 22H374 sends a
                // single IOReturn. The UUID belongs to SCAN_REQ/RESULT.
                const IOReturn completion = status.state == WLAN::ScanState::Complete ? kIOReturnSuccess : kIOReturnIOError;
                postEvent(ScanDoneEvent, &completion, sizeof(completion));
            }
        }
    }

    WLAN::LinkStatus link{};
    if (controller->radioRequest(WLAN::GetLinkStatus, nullptr, &link) != kIOReturnSuccess) {
        IOLockUnlock(controlLock);
        return;
    }
    IOLockLock(lock);
    const auto previous = linkState;
    linkState = link.state;
    IOLockUnlock(lock);
    if (previous != link.state) {
        if (link.state == WLAN::LinkState::Associated || link.state == WLAN::LinkState::Failed)
            postEvent(AssociationEvent);
        const bool up = link.state == WLAN::LinkState::Associated;
        if ((previous == WLAN::LinkState::Associated) != up) {
            publishLinkState(up);
            postEvent(LinkChangedEvent);
        }
    }
    IOLockUnlock(controlLock);
}

int WLANApple80211::ioctl(unsigned long command, void *data) {
    if (isInactive()) return ENODEV;
    switch (command) {
    case AppleSet:
    case AppleGet: {
        if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
        if (!data) return EINVAL;
        IOLockLock(controlLock);
        const auto result = wirelessIoctl(command, data);
        IOLockUnlock(controlLock);
        return result;
    }
    case SIOCGIFMEDIA: {
        if (!data) return EINVAL;
        auto &media = *static_cast<ifmediareq *>(data);
        const int capacity = media.ifm_count;
        if (capacity < 0) return EINVAL;
        IOLockLock(lock);
        const bool active = linkState == WLAN::LinkState::Associated;
        IOLockUnlock(lock);
        constexpr int mode = IFM_IEEE80211 | IFM_AUTO;
        media.ifm_current = media.ifm_active = mode;
        media.ifm_mask = 0;
        media.ifm_status = IFM_AVALID | (active ? IFM_ACTIVE : 0);
        if (!media.ifm_ulist) {
            media.ifm_count = 1;
            return 0;
        }
        if (!capacity) return 0;
        media.ifm_count = 1;
        return copyout(&mode, reinterpret_cast<user_addr_t>(media.ifm_ulist), sizeof(mode));
    }
    default:
        return EOPNOTSUPP;
    }
}

int WLANApple80211::join(user_addr_t address, size_t length) {
    if (length != AssociateBytes || !address) return EINVAL;
    uint8_t data[AssociateBytes];
    const auto copyError = copyin(address, data, sizeof(data));
    if (copyError) { memset_s(data, sizeof(data), 0, sizeof(data)); return copyError; }
    // _performAssociation in 22H374 writes version, SSID and BSSID at 0/16/52.
    // It writes the PMK inline for cipher 6 and separately for cipher 10.
    WLAN::RadioAssociationRequest target{};
    const auto version = WLAN::read32(data);
    const auto mode = WLAN::read16(data + 4);
    const auto auth = WLAN::read32(data + 12);
    const auto ssidLength = WLAN::read32(data + 16);
    const auto cipher = WLAN::read32(data + 0x44);
    if (version != 1 || mode != 2 || !ssidLength || ssidLength > WLAN::SSIDLimit) {
        memset_s(data, sizeof(data), 0, sizeof(data));
        return EINVAL;
    }
    target.ssidLength = uint8_t(ssidLength);
    memcpy(target.ssid, data + 20, ssidLength);
    memcpy(target.bssid, data + 52, sizeof(target.bssid));
    if (auth & 8) {
        target.wpa2 = true;
        if (cipher == 6 && WLAN::read32(data + 0x40) == sizeof(target.pmk)) {
            memcpy(target.pmk, data + 0x4c, sizeof(target.pmk));
            target.hasPMK = true;
        } else if (cipher == 10 && WLAN::read32(data + 0x1d8) == sizeof(target.pmk)) {
            memcpy(target.pmk, data + 0x1dc, sizeof(target.pmk));
            target.hasPMK = true;
        }
    }
    memset_s(data, sizeof(data), 0, sizeof(data));

    int result = EOPNOTSUPP;
    if ((!auth && !cipher) || target.hasPMK) {
        IOLockLock(lock);
        const auto token = scanToken;
        IOLockUnlock(lock);
        WLAN::ScanStatus scan{};
        IOReturn status = token.generation ? controller->radioRequest(WLAN::GetScanStatus, &token, &scan) : kIOReturnNotReady;
        if (status == kIOReturnSuccess && scan.state == WLAN::ScanState::Complete && scan.count <= WLAN::ScanResultLimit) {
            WLAN::NativeChannels channels{};
            if (scan.count) status = controller->radioRequest(WLAN::NativeGetChannels, nullptr, &channels);
            if (status == kIOReturnSuccess && channels.count > WLAN::ScanChannelLimit) status = kIOReturnIOError;
            WLAN::Association::Selection selection(target);
            for (uint32_t i = 0; status == kIOReturnSuccess && i < scan.count; ++i) {
                const WLAN::ScanIndex index{token.generation, i, 0};
                WLAN::ScanResult candidate{};
                status = controller->radioRequest(WLAN::GetScanResult, &index, &candidate);
                if (status == kIOReturnSuccess) selection.consider(candidate, channels.frequencies, channels.count);
            }
            if (status == kIOReturnSuccess) {
                switch (selection.status()) {
                case WLAN::Result::Success: {
                    const auto &best = selection.selected();
                    target.frequency = best.frequency;
                    memcpy(target.bssid, best.bssid, sizeof(target.bssid));
                    status = controller->radioRequest(WLAN::NativeAssociate, &target, nullptr);
                    if (status == kIOReturnSuccess) {
                        IOLockLock(lock);
                        selectedNetwork = best;
                        selectedNetwork.ssidLength = target.ssidLength;
                        memcpy(selectedNetwork.ssid, target.ssid, target.ssidLength);
                        IOLockUnlock(lock);
                    }
                    break;
                }
                case WLAN::Result::NotReady: status = kIOReturnNotFound; break;
                case WLAN::Result::Invalid: status = kIOReturnBadArgument; break;
                case WLAN::Result::Unsupported: status = kIOReturnUnsupported; break;
                default: status = kIOReturnIOError; break;
                }
            }
        } else if (status == kIOReturnSuccess) status = kIOReturnNotReady;
        result = bsdError(status);
    }
    memset_s(&target, sizeof(target), 0, sizeof(target));
    return result;
}

int WLANApple80211::wirelessIoctl(unsigned long command, void *data) {
    auto &request = *static_cast<AppleRequest *>(data);
    if (command == AppleGet && request.type == DriverVersion) {
        const auto &version = KMOD_INFO_NAME.version;
        const auto bytes = driverVersionBytes(version, sizeof(version), request.length);
        if (!bytes) {
            request.length = 0;
            return 0;
        }
        return reply(request, version, bytes);
    }
    if (command == AppleSet && request.type == Associate) return join(request.data, request.length);
    if (command == AppleSet && request.type == Scan) {
        if (request.length != ScanRequestBytes) return EINVAL;
        uint32_t version = 0;
        if (const auto error = copyin(request.data, &version, sizeof(version))) return error;
        if (version != 1) return EINVAL;
        char uuid[sizeof(scanUUID)]{};
        if (const auto error = copyin(request.data + ScanUUIDOffset, uuid, sizeof(uuid))) return error;
        WLAN::ScanRequest scan{};
        scan.passive = 1;
        WLAN::ScanToken token{};
        const auto status = controller->radioRequest(WLAN::StartScan, &scan, &token);
        if (status != kIOReturnSuccess) return bsdError(status);
        IOLockLock(lock);
        scanToken = token;
        scanIndex = 0;
        scanState = WLAN::ScanState::Starting;
        memcpy(scanUUID, uuid, sizeof(scanUUID));
        IOLockUnlock(lock);
        return 0;
    }
    if (command == AppleGet && request.type == ScanResult) {
        if (request.length != ScanResultBytes) return EINVAL;
        char uuid[sizeof(scanUUID)]{};
        if (const auto error = copyin(request.data + ResultUUIDOffset, uuid, sizeof(uuid))) return error;
        IOLockLock(lock);
        const WLAN::ScanToken token = scanToken;
        const WLAN::ScanIndex index{token.generation, scanIndex, 0};
        const auto state = scanState;
        const bool matches = !uuid[0] || !memcmp(uuid, scanUUID, sizeof(uuid));
        IOLockUnlock(lock);
        if (!matches || !index.generation || state != WLAN::ScanState::Complete) return ENOENT;
        WLAN::ScanStatus scan{};
        if (const auto status = controller->radioRequest(WLAN::GetScanStatus, &token, &scan)) return bsdError(status);
        // Both synchronous and asynchronous 22H374 scan readers treat EIO
        // from the legacy ioctl as the end of result enumeration.
        if (index.index >= scan.count) return EIO;
        WLAN::ScanResult entry{};
        if (const auto status = controller->radioRequest(WLAN::GetScanResult, &index, &entry)) return bsdError(status);
        if (const auto error = replyNetwork(request, entry, uuid)) return error;
        IOLockLock(lock);
        if (scanToken.generation == index.generation && scanIndex == index.index) ++scanIndex;
        IOLockUnlock(lock);
        return 0;
    }
    if (command == AppleSet && request.type == Disassociate)
        return bsdError(controller->radioRequest(WLAN::LeaveNetwork, nullptr, nullptr));
    if (command == AppleSet && request.type == Power) {
        uint32_t power[3]{};
        if (!request.data || request.length < sizeof(power)) return EINVAL;
        if (const auto error = copyin(request.data, power, sizeof(power))) return error;
        if (power[0] != 1 || power[1] != 1 || power[2] > 1) return EINVAL;
        // A published interface already has a running firmware data plane.
        return power[2] == 1 ? 0 : EOPNOTSUPP;
    }
    if (command == AppleGet && request.type == CardCapabilities) {
        // 22H374 consumes a raw capability bitset, without a version header.
        uint8_t capabilities[19]{};
        capabilities[0] = 1 << 3; // CCMP
        capabilities[1] = 1 << 6; // WPA2
        return reply(request, capabilities, sizeof(capabilities));
    }
    if (command == AppleGet && request.type == Power) {
        const uint32_t power[] = {1, 1, 1, 0, 0, 0};
        return reply(request, power, sizeof(power));
    }
    if (command == AppleGet && (request.type == SupportedChannels || request.type == HardwareChannels)) {
        WLAN::NativeChannels available{};
        if (const auto status = controller->radioRequest(WLAN::NativeGetChannels, nullptr, &available)) return bsdError(status);
        struct {
            uint32_t version, count;
            AppleChannel channels[WLAN::ScanChannelLimit];
        } result{};
        if (available.count > WLAN::ScanChannelLimit) return EIO;
        result.version = 1;
        result.count = available.count;
        for (unsigned i = 0; i < available.count; ++i) result.channels[i] = appleChannel(available.frequencies[i]);
        return reply(request, &result, 8 + available.count * sizeof(AppleChannel));
    }
    if (command == AppleGet && request.type == GetOperationMode) {
        const uint32_t station[] = {1, 1};
        return reply(request, station, sizeof(station));
    }
    if (command == AppleGet && (request.type == GetState || request.type == GetSSID ||
        request.type == GetBSSID || request.type == GetChannel || request.type == AssociateResult ||
        request.type == CurrentNetwork)) {
        WLAN::LinkStatus link{};
        if (const auto status = controller->radioRequest(WLAN::GetLinkStatus, nullptr, &link)) return bsdError(status);
        const bool joined = link.state == WLAN::LinkState::Associated;
        if (request.type == AssociateResult) {
            // 22H374 polls value until nonzero: 1 is success, 2 is failure.
            request.value = joined ? 1 : link.state == WLAN::LinkState::Failed ? 2 : 0;
            if (!request.data && !request.length) return 0;
            const uint32_t result[] = {1, joined ? 1u : link.state == WLAN::LinkState::Failed ? 2u : 0u};
            return reply(request, result, sizeof(result));
        }
        if (request.type == GetState) {
            IOLockLock(lock);
            const bool scanning = scanState == WLAN::ScanState::Starting || scanState == WLAN::ScanState::Running;
            IOLockUnlock(lock);
            const uint32_t result[] = {1, joined ? 4u : link.state == WLAN::LinkState::Securing ? 3u :
                link.state == WLAN::LinkState::Joining ? 2u : scanning ? 1u : 0u};
            return reply(request, result, sizeof(result));
        }
        if (!joined) return ENOTCONN;
        if (request.type == CurrentNetwork) {
            IOLockLock(lock);
            const auto entry = selectedNetwork;
            IOLockUnlock(lock);
            if (entry.frequency != link.frequency || memcmp(entry.bssid, link.bssid, sizeof(entry.bssid))) return ENOENT;
            return replyNetwork(request, entry, nullptr);
        }
        if (request.type == GetChannel) {
            const struct { uint32_t version; AppleChannel channel; } result{1, appleChannel(link.frequency)};
            return reply(request, &result, sizeof(result));
        }
        if (request.type == GetSSID) {
            if (link.ssidLength > WLAN::SSIDLimit) return EIO;
            struct { uint32_t version, length; uint8_t ssid[WLAN::SSIDLimit]; } result{1, link.ssidLength, {}};
            memcpy(result.ssid, link.ssid, link.ssidLength);
            return reply(request, &result, sizeof(result));
        }
        struct { uint32_t version; uint8_t address[6]; uint8_t padding[2]; } result{1, {}, {}};
        memcpy(result.address, link.bssid, sizeof(link.bssid));
        return reply(request, &result, sizeof(result));
    }
    return EOPNOTSUPP;
}
