// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "WLANWLFW.h"

class IOService;
namespace WLAN {
class FirmwareClient {
    struct State;
    State *state;
    explicit FirmwareClient(State *);
    ~FirmwareClient() = default;
public:
    static FirmwareClient *create(IOService *,uint64_t,uint32_t);
    FirmwareClient(const FirmwareClient &) = delete;
    FirmwareClient &operator=(const FirmwareClient &) = delete;
    Result bootstrap(const FirmwareConfiguration &,uint64_t);
    bool copyFactoryAddress(uint8_t (&address)[6]) const;
    Result enable();
    Result disable();
    Result check();
    Result shutdown();
    Result destroy();
};
}
