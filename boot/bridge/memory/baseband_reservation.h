// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "firmware_reservation.h"
#include <BasebandMemory.h>

namespace BasebandBridge {
constexpr uint32_t EfiReserved = 0, EfiLoader = 2;

constexpr Baseband::Region remoteRegion(bool wlan) {
    return wlan ? Baseband::Region{0x95715000, 0x100000} : Baseband::Region{0x88f00000, 0x200000};
}

inline bool reservationsValid(const Baseband::MemoryHandoff &record, const void *map,
                              size_t bytes, size_t stride, bool wlan) {
    if (!record.valid()) return false;
    const Baseband::Region reserved[] = {{BRIDGE_SMEM_BASE, BRIDGE_SMEM_BYTES},
        remoteRegion(wlan), record.layout.modem, record.layout.mba};
    for (const auto &r : reserved)
        if (!bridge_firmware_region(map, bytes, stride, r.address, r.bytes, EfiReserved)) return false;
    const Baseband::Region allocated[] = {record.layout.metadata, record.image, record.arena};
    for (const auto &r : allocated)
        if (!bridge_firmware_region(map, bytes, stride, r.address, r.bytes, EfiLoader)) return false;
    return true;
}
}
