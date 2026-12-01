// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <WLANProtocol.h>
#include <sys/errno.h>

namespace WLAN { namespace Apple80211ABI {
inline int associateResult(int error, LinkState state, int32_t &value) {
    // The 22H374 synchronous caller only continues polling on a successful
    // GET21 with value 0. A busy radio lock means no current result is available.
    if (error == EBUSY) {
        value = 0;
        return 0;
    }
    if (error) return error;
    value = state == LinkState::Associated ? 1 : state == LinkState::Failed ? 2 : 0;
    return 0;
}
}}
