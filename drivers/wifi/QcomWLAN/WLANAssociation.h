// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "WLANRadioWire.h"

namespace WLAN { namespace Association {
class ManagementRetry {
    uint64_t nextAttempt = 0;
    unsigned attempts = 0;
public:
    bool ready(uint64_t nowMS) const { return attempts < 3 && nowMS >= nextAttempt; }
    unsigned submitted() const { return attempts; }
    void record(uint64_t nowMS,Result result) {
        if (result == Result::Success) {
            ++attempts;
            nextAttempt = nowMS + 1000;
        } else if (result == Result::Busy) {
            nextAttempt = nowMS + 100;
        }
    }
};

struct LegacyRates {
    uint8_t bytes[32]{};
    uint8_t count = 0;
};

inline bool hasChannel(const uint16_t *channels, unsigned count, uint16_t frequency) {
    for (unsigned i = 0; i < count; ++i) if (channels[i] == frequency) return true;
    return false;
}

inline Result channelStatus(uint16_t frequency, bool available) {
    if (!available) return Result::Invalid;
    // Initial transmit support is limited to channels 1–11 and 36–48.
    if (frequency > 2462 && (frequency < 5180 || frequency > 5240)) return Result::Unsupported;
    return Result::Success;
}

template<class BSS> bool matchesSSID(const BSS &bss, const RadioAssociationRequest &request, bool allowHidden) {
    if (!bss.ssidLength) return allowHidden;
    return bss.ssidLength == request.ssidLength && bss.ssidLength <= sizeof(bss.ssid) &&
        RadioWire::same(bss.ssid, request.ssid, bss.ssidLength);
}

constexpr uint8_t RSNSuite[] = {0, 0x0f, 0xac};

inline bool hasRSNSuite(RadioWire::Span &list, uint8_t selector) {
    if (list.size < 2) return false;
    const unsigned count = read16(list.data);
    list = {list.data + 2, list.size - 2};
    if (!count || count > list.size / 4) return false;
    bool found = false;
    for (unsigned i = 0; i < count; ++i) {
        const auto *entry = list.data + 4 * i;
        found |= RadioWire::same(entry, RSNSuite, sizeof(RSNSuite)) && entry[3] == selector;
    }
    list = {list.data + 4 * count, list.size - 4 * count};
    return found;
}

inline bool supportsWPA2(RadioWire::Span rsn) {
    if (rsn.size < 6 || read16(rsn.data) != 1 || rsn.data[5] != 4 ||
        !RadioWire::same(rsn.data + 2, RSNSuite, sizeof(RSNSuite))) return false;
    rsn = {rsn.data + 6, rsn.size - 6};
    return hasRSNSuite(rsn, 4) && hasRSNSuite(rsn, 2) &&
        (!rsn.size || (rsn.size >= 2 && !(read16(rsn.data) & (1u << 6))));
}

template<class BSS> Result stationParameters(const BSS &bss, bool wpa2, LegacyRates &rates) {
    if (!(bss.capability & 1) || bool(bss.capability & 16) != wpa2 || bss.ieLength > sizeof(bss.ies))
        return Result::Unsupported;
    rates.count = 0;
    bool supportedRSN = false;
    unsigned offset = 0;
    while (offset < bss.ieLength) {
        if (bss.ieLength - offset < 2) return Result::Unsupported;
        const unsigned tag = bss.ies[offset++], length = bss.ies[offset++];
        if (length > bss.ieLength - offset) return Result::Unsupported;
        const auto *value = bss.ies + offset;
        if (tag == 48) supportedRSN = supportsWPA2({value, length});
        if (tag == 1 || tag == 50) {
            if (length > sizeof(rates.bytes) - rates.count) return Result::Unsupported;
            RadioWire::copy(rates.bytes + rates.count, value, length);
            rates.count += uint8_t(length);
        }
        offset += length;
    }
    if (!rates.count || (wpa2 && !supportedRSN)) return Result::Unsupported;
    return Result::Success;
}

class Selection {
    const RadioAssociationRequest &request;
    bool anyBSSID;
    ScanResult best{};
    Result rejected = Result::NotReady;

public:
    explicit Selection(const RadioAssociationRequest &target) : request(target), anyBSSID(false) {
        const uint8_t zero[6]{}, broadcast[6]{255, 255, 255, 255, 255, 255};
        anyBSSID = RadioWire::same(target.bssid, zero, sizeof(zero)) ||
            RadioWire::same(target.bssid, broadcast, sizeof(broadcast));
    }

    void consider(const ScanResult &bss, const uint16_t *channels, unsigned channelCount) {
        if ((!anyBSSID && !RadioWire::same(bss.bssid, request.bssid, sizeof(bss.bssid))) ||
            !matchesSSID(bss, request, !anyBSSID)) return;

        auto status = channelStatus(bss.frequency, hasChannel(channels, channelCount, bss.frequency));
        if (status == Result::Success && !RadioWire::unicast(bss.bssid)) status = Result::Invalid;
        if (status == Result::Success) {
            LegacyRates rates;
            status = stationParameters(bss, request.wpa2, rates);
        }
        if (status == Result::Success) {
            if (!best.frequency || bss.rssi > best.rssi) best = bss;
        } else if (status == Result::Unsupported || rejected == Result::NotReady) rejected = status;
    }

    const ScanResult &selected() const { return best; }
    Result status() const { return best.frequency ? Result::Success : rejected; }
};
}}
