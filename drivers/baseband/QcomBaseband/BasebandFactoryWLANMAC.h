// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "BasebandQRTR.h"

namespace Baseband {
// Stock sagit CNSS requests DMS Get MAC Address with device 0 (WLAN).
class FactoryWLANMAC {
    enum class Phase { Discover, Send, Wait, Close, Done };
    static constexpr uint16_t GetMAC = 0x005c;
    static constexpr uint64_t DiscoveryPollUS = 250000, TimeoutUS = 3000000;
    static constexpr uint32_t ModemNode = 0;
    Phase phase = Phase::Done;
    uint64_t epoch = 0, nextDiscovery = 0, sendDeadline = 0;
    uint32_t client = 0;

    static bool decode(const QMI::Message &message, uint8_t (&address)[6]) {
        QMI::TLVs fields(message.payload, message.bytes);
        const uint8_t *mac = nullptr, *value;
        uint16_t length;
        uint8_t tag;
        while (fields.next(tag, value, length)) if (tag == 0x10) {
            if (mac || length != 7 || value[0] != 6 || (value[1] & 1)) return false;
            mac = value + 1;
        }
        if (!mac || !fields.valid()) return false;
        uint8_t nonzero = 0;
        for (unsigned i = 0; i < 6; ++i) nonzero |= mac[i];
        if (!nonzero) return false;
        for (unsigned i = 0; i < 6; ++i) address[i] = mac[i];
        return true;
    }
public:
    static constexpr char Property[] = "WLANFactoryMACAddress";

    void start(uint64_t generation) {
        epoch = generation;
        client = 0;
        nextDiscovery = sendDeadline = 0;
        phase = generation ? Phase::Discover : Phase::Done;
    }
    bool owns(const QRTR::Packet &packet, uint32_t local) const {
        return client && packet.type == QRTR::Data && packet.destinationNode == local && packet.destinationPort == client;
    }
    template<class Endpoint> Result feed(QRTR::Router<Endpoint> &router, uint64_t generation,
        const void *wire, size_t bytes, uint64_t now, QRTR::Event &event) const {
        const auto r = router.feed(generation, wire, bytes, now, event);
        // This optional client must not fault the shared baseband on an invalid DMS reply.
        return r == Result::Invalid ? Result::NotReady : r;
    }
    bool onEvent(uint64_t generation, const QRTR::Event &event, uint8_t (&address)[6]) {
        if (!epoch || generation != epoch || phase != Phase::Wait || event.client != client) return false;
        if (event.type == QRTR::EventType::Timeout) phase = Phase::Close;
        if (event.type != QRTR::EventType::Response || event.service != QMI::DMS || event.message.id != GetMAC)
            return false;
        phase = Phase::Close;
        return event.result == Result::OK && decode(event.message, address);
    }
    template<class Endpoint> void progress(QRTR::Router<Endpoint> &router, uint64_t generation, uint64_t now,
                                            bool transmitIdle) {
        if (!epoch || generation != epoch || phase == Phase::Done) return;
        if (phase == Phase::Wait && router.clientReady(epoch, client)) return;
        if (phase == Phase::Wait || (phase == Phase::Send && now >= sendDeadline)) phase = Phase::Close;
        if (!transmitIdle) return;
        if (phase == Phase::Discover) {
            if (now < nextDiscovery || now > UINT64_MAX - TimeoutUS) return;
            const auto r = router.open(epoch, QMI::DMS, 1, QRTR::AnyInstance, client, ModemNode);
            if (r == Result::Busy || r == Result::NotReady) { nextDiscovery = now + DiscoveryPollUS; return; }
            if (r != Result::OK) { phase = Phase::Done; return; }
            sendDeadline = now + TimeoutUS;
            phase = Phase::Send;
        }
        if (phase == Phase::Send) {
            constexpr uint8_t request[] = {1, 4, 0, 0, 0, 0, 0};
            const auto r = router.request(epoch, client, GetMAC, request, sizeof(request), now, sendDeadline - now);
            if (r == Result::Busy) return;
            phase = r == Result::OK ? Phase::Wait : Phase::Close;
            return;
        }
        if (phase == Phase::Close && router.close(epoch, client, now) != Result::Busy) {
            client = 0;
            phase = Phase::Done;
        }
    }
};
} // namespace Baseband
