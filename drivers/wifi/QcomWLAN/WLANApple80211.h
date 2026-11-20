// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <sys/kpi_mbuf.h>
#include <WLANProtocol.h>
#include "WLANRadioWire.h"
#include "WLANNetworkingABI.h"

class QcomWLAN;
class WLANEthernetInterface;

namespace WLAN {
// These selectors are used by the in-kernel BSD interface. External clients
// cannot dispatch them through QcomWLANUserClient.
enum NativeSelector : uint32_t {
    NativeAssociate = 0x1000, NativeTransmit, NativeInstallKey, NativeAuthorize, NativeGetChannels
};
struct NativeFrame {
    const void *bytes;
    size_t length;
};
struct NativeChannels {
    uint16_t frequencies[ScanChannelLimit];
    unsigned count;
};
}

class WLANApple80211 : public IOEthernetController {
    OSDeclareDefaultStructors(WLANApple80211);

    friend class WLANEthernetInterface;

    QcomWLAN *controller = nullptr;
    IOLock *lock = nullptr;
    IOLock *controlLock = nullptr;
    IONetworkInterface *network = nullptr;
    ifnet_t interface = nullptr;
    bool removing = false;
    IOEthernetAddress macAddress{};
    WLAN::ScanToken scanToken{};
    uint32_t scanIndex = 0;
    WLAN::ScanState scanState = WLAN::ScanState::Idle;
    WLAN::LinkState linkState = WLAN::LinkState::Disconnected;
    WLAN::ScanResult selectedNetwork{};
    char scanUUID[64]{};

    bool networkAttached(ifnet_t);
    void networkDetached(ifnet_t);
    void detachNetwork();
    ifnet_t copyInterface();
    void postEvent(uint32_t, const void * = nullptr, size_t = 0);
    void publishLinkState(bool);
    int join(user_addr_t, size_t);
    int wirelessIoctl(unsigned long, void *);
    int ioctl(unsigned long, void *);
    IONetworkInterface *createInterface() override;
    IOReturn getHardwareAddress(IOEthernetAddress *) override;
    IOReturn enable(IONetworkInterface *) override;
    IOReturn disable(IONetworkInterface *) override;
    IOReturn setMulticastMode(bool) override;
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override;
    UInt32 outputPacket(mbuf_t, void *) override;

public:
    static WLANApple80211 *publish(QcomWLAN *, const uint8_t *);
    void registerService(IOOptionBits options = 0) override;
    void unpublish();
    void refresh();
    bool networkReady();
    void receive(const void *, size_t);
    void stop(IOService *) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
};
