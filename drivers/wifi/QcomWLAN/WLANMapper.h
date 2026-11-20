// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <IOKit/IOMapper.h>
#include "WLANLifecycle.h"

class WLANMapper : public IOMapper {
    OSDeclareDefaultStructors(WLANMapper);
    struct State;
    State *state = nullptr;
protected:
    bool initHardware(IOService *) APPLE_KEXT_OVERRIDE;
public:
    static WLAN::Result create(IOService *provider,WLANMapper *&out);
    bool start(IOService *) APPLE_KEXT_OVERRIDE;
    WLAN::Result isolate(uint64_t epoch);
    WLAN::Result shutdown(uint64_t epoch);
    uint64_t getPageSize() const APPLE_KEXT_OVERRIDE { return 4096; }
    IOReturn iovmMapMemory(IOMemoryDescriptor *,uint64_t,uint64_t,uint32_t,
        const IODMAMapSpecification *,IODMACommand *,const IODMAMapPageList *,
        uint64_t *,uint64_t *) APPLE_KEXT_OVERRIDE;
    IOReturn iovmUnmapMemory(IOMemoryDescriptor *,IODMACommand *,uint64_t,uint64_t) APPLE_KEXT_OVERRIDE;
    IOReturn iovmInsert(uint32_t,uint64_t,uint64_t,uint64_t,uint64_t) APPLE_KEXT_OVERRIDE {
        return kIOReturnUnsupported;
    }
    uint64_t mapToPhysicalAddress(uint64_t) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
};
