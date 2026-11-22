// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <IOKit/IOMapper.h>
#include <GPUNativeMemory.h>
#include <GPUDiagnostics.h>
#include <GPUMappingBounds.h>
#include <GPUAddressSpaceReuse.h>
class QcomGPU;
class IOMemoryMap;
namespace Adreno {struct FirmwareHandoff;}
namespace Adreno {struct PageTableContext;}
class QcomGPUBuffer;
class QcomGPUAddressSpace;
class OSArray;
class QcomGPUMapper : public IOMapper {
    OSDeclareDefaultStructors(QcomGPUMapper);
    struct State;
    State *fState=nullptr;
    friend class QcomGPUAddressSpace;
    bool fAttached=false,fStarted=false;
    static void interruptAction(OSObject *,class IOInterruptEventSource *,int);
protected:
    bool initHardware(IOService *) APPLE_KEXT_OVERRIDE;
public:
    struct RetiredPageCacheStatistics {
        uint64_t cachedPages=0,droppedPages=0,validationFailures=0;
        uint64_t cachedRoots=0,cachedRootPages=0,droppedRoots=0,droppedRootPages=0,rootValidationFailures=0;
        bool cacheAllowed=true;
    };
    static QcomGPUMapper *create(QcomGPU *,IOService *,IOMemoryMap *);
    bool start(IOService *) APPLE_KEXT_OVERRIDE;
    bool shutdown();
    bool healthy() const;
    bool retainFirmware(const Adreno::FirmwareHandoff &);
    bool synchronizeForRecovery(); // CP/AXI stopped; configuration and pinned firmware unchanged
    bool privateAddressSpacesReady() const;
    uint64_t apertureBytes() const;
    GPU::Native::Memory::MappingUsage memoryUsage() const;
    GPU::Diagnostics::AddressSpaces::Snapshot addressSpaceStatistics() const;
    GPU::MappingBounds::Snapshot mappingWorkStatistics() const;
    GPU::AddressSpaceReuse::Snapshot contextReuseStatistics() const;
    RetiredPageCacheStatistics retiredPageCacheStatistics() const;
    void setMemoryPressureCacheAllowed(bool);
    bool trimRetiredTablePages(unsigned budget,unsigned &released);
    bool trimRetiredContextRoots(unsigned budget,unsigned &roots,unsigned &pages);
    QcomGPUAddressSpace *createAddressSpace(const QcomGPUBuffer *,const QcomGPUBuffer *,
        const QcomGPUBuffer *,const QcomGPUBuffer *,QcomGPUBuffer *const *,unsigned,OSArray *commands=nullptr,bool compositor=false,
        const GPU::MappingBounds::Plan *bounds=nullptr,const void *contextOwner=nullptr,
        QcomGPUAddressSpace *retired=nullptr,const QcomGPUBuffer *preemptionState=nullptr,const QcomGPUBuffer *priorityState=nullptr); // borrowed; kernel-owned CP banks only
    bool restoreKernelContext(); // real ME/PFP halt and AXI drain required
    uint64_t kernelContext() const;
    bool kernelContextSelected() const; // read-only check; permits a recorded non-stalled fault
    bool probeContextSelected(uint64_t ttbr) const; // read-only registered-root observation
    struct ContextFault {
        uint64_t address=0;
        unsigned asid=0;
        bool registered=false;
    };
    bool getContextFault(ContextFault &) const;
    bool retainsMemory(IOMemoryDescriptor *) const;
    bool validateBufferMapping(const QcomGPUBuffer &,IOMemoryDescriptor *,IODMACommand *) const;
    bool armPurgeableUnmap(IOMemoryDescriptor *,IODMACommand *,uint64_t,uint64_t);
    bool parkedPurgeableMapping(IOMemoryDescriptor *,IODMACommand *,uint64_t,uint64_t) const;
    bool releasePurgeableReservation(IOMemoryDescriptor *,IODMACommand *,uint64_t,uint64_t);
    uint64_t getPageSize() const APPLE_KEXT_OVERRIDE {return 4096;}
    IOReturn iovmMapMemory(IOMemoryDescriptor *,uint64_t,uint64_t,uint32_t,const IODMAMapSpecification *,
        IODMACommand *,const IODMAMapPageList *,uint64_t *,uint64_t *) APPLE_KEXT_OVERRIDE;
    IOReturn iovmUnmapMemory(IOMemoryDescriptor *,IODMACommand *,uint64_t,uint64_t) APPLE_KEXT_OVERRIDE;
    IOReturn iovmInsert(uint32_t,uint64_t,uint64_t,uint64_t,uint64_t) APPLE_KEXT_OVERRIDE {return kIOReturnUnsupported;}
    uint64_t mapToPhysicalAddress(uint64_t) APPLE_KEXT_OVERRIDE;
    void free() APPLE_KEXT_OVERRIDE;
};
class QcomGPUAddressSpace : public OSObject {
    OSDeclareDefaultStructors(QcomGPUAddressSpace);
    friend class QcomGPUMapper;
    struct State;
    State *fState=nullptr;
    QcomGPUMapper *fMapper=nullptr;
public:
    Adreno::PageTableContext context() const;
    bool faultPageMapped(uint64_t address) const;
    void markSubmitted();
    bool retire(bool completed=false);
    bool reusableBy(const void *contextOwner) const;
    void free() APPLE_KEXT_OVERRIDE;
};
