// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "WLANRadioWire.h"

namespace WLAN {
class Radio;

// WPA2-Personal (AKM PSK, pairwise and group CCMP-128). The radio work loop
// owns this state across management and Ethernet events for one association.
class WPA2Supplicant {
    enum class Stage : uint8_t {
        Off, First, SendSecond, Third, PairwiseKey, GroupKey, SendFourth,
        Authorize, Complete, RekeyGroup, SendGroupReply, ResendReply, Failed
    };
    static constexpr size_t MaximumEAPOL = 512;
    Stage state = Stage::Off;
    uint8_t self[6]{}, accessPoint[6]{};
    uint8_t pmk[32]{}, anonce[32]{}, snonce[32]{}, ptk[48]{};
    uint8_t firstReplay[8]{}, acceptedReplay[8]{};
    bool acceptedPairwise = false;
    uint8_t response[14 + 99 + 22]{};
    size_t responseLength = 0;
    RadioKey group{};
    uint8_t installedGroup[4][20]{};
    uint8_t installedGroupMask = 0;

    void derivePTK();
    void prepare(const uint8_t *, uint16_t, bool);
    bool validMIC(const uint8_t *, size_t) const;
    bool readGroupKey(const uint8_t *, size_t);
    int installedGroupIndex() const;

public:
    Result begin(const uint8_t *, const uint8_t *, const uint8_t *);
    bool consume(const void *, size_t);
    Result advance(Radio &);
    void reset();
};
}
