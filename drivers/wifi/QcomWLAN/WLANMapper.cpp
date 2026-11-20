// SPDX-License-Identifier: GPL-2.0-only
#include "WLANMapper.h"
#include "../../bus/QcomSMMU/HardwareContext.h"
#include "../../bus/QcomSMMU/IOTableMemory.h"
#include "../../bus/QcomSMMU/MappingEngine.h"
#include "../../bus/QcomSMMU/PhysicalPages.h"
#include <IOKit/IODMACommand.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <mach/vm_param.h>

OSDefineMetaClassAndStructors(WLANMapper,IOMapper);

namespace {
using namespace QcomPower;
constexpr uint64_t ANOC2Base = 0x016c0000, ANOC2Length = 0x40000;
constexpr uint64_t IOVAStart = 0xa0000000, IOVAEnd = 0xb0000000;
constexpr unsigned InputBits = 35, OutputBits = 36, RecordCount = 128;
constexpr unsigned Stage1Banks = 10, StreamGroups = 14;
constexpr uint32_t BankBase = 0x20000, BankStride = 0x1000, GlobalBankBase = 0x1000;
constexpr uint16_t StationStreams[] = {0x1900, 0x1901};
constexpr uint32_t ValidStream = 1u << 31, FaultStream = 2u << 16;
constexpr uint32_t StreamType = 3u << 16;
constexpr uint32_t StreamRoute = StreamType | 0xff;
constexpr uint32_t BankRegisters[] = {0x10, 0x30, 0x34, 0x38, 0x3c};

WLAN::Result result(Status status) {
    switch (status) {
    case OK: return WLAN::Result::Success;
    case Invalid: return WLAN::Result::Invalid;
    case NotReady: return WLAN::Result::NotReady;
    case Busy: return WLAN::Result::Busy;
    case TimedOut: return WLAN::Result::Timeout;
    case Denied: case Unsupported: return WLAN::Result::Unsupported;
    default: return WLAN::Result::Fault;
    }
}
IOReturn native(Status status) {
    switch (result(status)) {
    case WLAN::Result::Success: return kIOReturnSuccess;
    case WLAN::Result::Invalid: return kIOReturnBadArgument;
    case WLAN::Result::NotReady: return kIOReturnNotReady;
    case WLAN::Result::Busy: return kIOReturnBusy;
    case WLAN::Result::Timeout: return kIOReturnTimeout;
    case WLAN::Result::Unsupported: return kIOReturnUnsupported;
    default: return kIOReturnIOError;
    }
}
struct PhysicalSource {
    IOMemoryDescriptor *memory;
    const IODMAMapPageList *list;
    bool hasPageList() const { return list; }
    uint64_t pageOffset() const { return list->pageOffset; }
    uint64_t pageCount() const { return list->pageListCount; }
    uint64_t pageFrame(unsigned index) const { return list->pageList[index].phys_addr; }
    uint64_t segment(uint64_t offset,uint64_t &span) {
        IOByteCount bytes = 0;
        const auto address = memory->getPhysicalSegment(offset,&bytes,kIOMemoryMapperNone);
        span = bytes;
        return address;
    }
};
}

struct WLANMapper::State {
    struct References {
        void retain(uintptr_t m,uintptr_t c) {
            reinterpret_cast<IOMemoryDescriptor *>(m)->retain();
            reinterpret_cast<IODMACommand *>(c)->retain();
        }
        void release(uintptr_t m,uintptr_t c) {
            reinterpret_cast<IODMACommand *>(c)->release();
            reinterpret_cast<IOMemoryDescriptor *>(m)->release();
        }
    } references;
    IOService *provider;
    IOLock *lock = IOLockAlloc();
    IOMemoryMap *mapping = nullptr;
    volatile uint8_t *registers = nullptr;
    SMMU::HardwareContext<State> context{*this};
    SMMU::IOTableMemory<State> storage{*this,OutputBits};
    SMMU::PageTables<decltype(storage)> tables{storage};
    using Engine = SMMU::MappingEngine<decltype(tables),decltype(context),References,RecordCount>;
    Engine engine{tables,context,references};
    Engine::Record records[RecordCount]{};
    SMMU::Stream streams[2]{};
    unsigned bank = Stage1Banks, asid = 0, vmid = 0;
    uint32_t control = UINT32_MAX, priorCBAR = 0, priorCBA2R = 0;
    uint32_t priorBank[sizeof(BankRegisters) / sizeof(BankRegisters[0])]{};
    uint32_t priorS2CR[2]{};
    uint64_t isolatedEpoch = 0;
    Status last = NotReady;
    bool started = false, attached = false, running = false, detachedRoot = false, restoreBank = false;
    unsigned restoredStreams = 0;
    explicit State(IOService *p) : provider(p) { provider->retain(); }
    ~State() { OSSafeReleaseNULL(mapping); OSSafeReleaseNULL(provider); if (lock) IOLockFree(lock); }

    uint32_t read(uint32_t offset) {
        if (!registers || offset > ANOC2Length - 4 || (offset & 3)) return UINT32_MAX;
        const auto value = *reinterpret_cast<volatile const uint32_t *>(registers + offset);
        __asm__ volatile("dmb oshld" ::: "memory");
        return value;
    }
    uint64_t read64(uint32_t offset) {
        if (!registers || offset > ANOC2Length - 8 || (offset & 7)) return UINT64_MAX;
        const auto value = *reinterpret_cast<volatile const uint64_t *>(registers + offset);
        __asm__ volatile("dmb oshld" ::: "memory");
        return value;
    }
    void write(uint32_t offset,uint32_t value) { *reinterpret_cast<volatile uint32_t *>(registers + offset) = value; }
    void write64(uint32_t offset,uint64_t value) { *reinterpret_cast<volatile uint64_t *>(registers + offset) = value; }
    void barrier() { __asm__ volatile("dsb osh" ::: "memory"); }
    void delay(unsigned us) { IODelay(us); }
    Status noteFailure(const char *stage,Status status,uint32_t offset = UINT32_MAX,
                       uint64_t expected = 0,uint64_t observed = 0) {
        provider->setProperty("WLANMapperFailureStage",stage);
        provider->setProperty("WLANMapperFailureStatus",uint32_t(status),32);
        if (offset == UINT32_MAX) {
            provider->removeProperty("WLANMapperFailureRegister");
            provider->removeProperty("WLANMapperFailureExpected");
            provider->removeProperty("WLANMapperFailureObserved");
        } else {
            provider->setProperty("WLANMapperFailureRegister",offset,32);
            provider->setProperty("WLANMapperFailureExpected",expected,64);
            provider->setProperty("WLANMapperFailureObserved",observed,64);
        }
        return status;
    }
    Status contextFailure(const char *stage,Status status) {
        uint64_t failure[4]{};
        if (context.copyWriteFailure(failure))
            return noteFailure(stage,status,uint32_t(failure[0]),failure[2] & failure[1],failure[3] & failure[1]);
        return noteFailure(stage,status);
    }
    Status restoreRegister(const char *stage,uint32_t offset,uint32_t value) {
        write(offset,value); barrier();
        const auto observed = read(offset);
        return observed == value ? OK : noteFailure(stage,Failed,offset,value,observed);
    }
    uint32_t cb() const { return BankBase + bank * BankStride; }
    uint32_t cbar(unsigned index) const { return GlobalBankBase + 4 * index; }
    uint32_t cba2r(unsigned index) const { return GlobalBankBase + 0x800 + 4 * index; }
    Status accessible() {
        if (!registers || control == UINT32_MAX) return NotReady;
        return read(0) == control && read(0x20) == 0x48017a0e && read(0x24) == 0x4000800a &&
            read(0x28) == 0x7111 ? OK : Failed;
    }
    Status isolated() {
        if (accessible() != OK || !(control & (1u << 10))) return NotReady;
        for (const auto &stream : streams) {
            const auto smr = read(0x800 + 4 * stream.slot), route = read(0xc00 + 4 * stream.slot);
            if (smr != 0 && smr != stream.id && smr != (ValidStream | stream.id)) return Denied;
            if (route == UINT32_MAX || (route & StreamType) != FaultStream) return Busy;
        }
        return OK;
    }
    Status rootDetached() { return context.hasHardwareOwnership() ? context.rootDetached() : OK; }
    Status sync() { return context.hasHardwareOwnership() ? context.sync() : OK; }

    Status select() {
        if (accessible() != OK) return NotReady;
        unsigned slots = 0;
        bool referenced[Stage1Banks]{};
        for (unsigned slot = 0; slot < StreamGroups; ++slot) {
            const auto smr = read(0x800 + 4 * slot), s2cr = read(0xc00 + 4 * slot);
            if (smr == UINT32_MAX || s2cr == UINT32_MAX) return Failed;
            if (smr & ValidStream) {
                const uint32_t mask = (smr >> 16) & 0x7fff;
                for (auto stream : StationStreams)
                    if (!((smr ^ stream) & 0x1fff & ~mask)) return Denied;
                if (!(s2cr & StreamType) && (s2cr & 0xff) < Stage1Banks) referenced[s2cr & 0xff] = true;
            } else if (!smr && s2cr == 0x200ff && slots < 2) {
                streams[slots] = {uint16_t(slot),StationStreams[slots]};
                priorS2CR[slots++] = s2cr;
            }
        }
        if (slots != 2) return NotReady;
        bool reservedVMIDs[256]{};
        bool reservedASIDs[256]{};
        for (unsigned i = 0; i < Stage1Banks; ++i) {
            const uint32_t base = BankBase + i * BankStride;
            const auto sctlr = read(base), route = read(cbar(i)), format = read(cba2r(i));
            const auto tcr = read(base + 0x30), id = read(base + 0x34), fsr = read(base + 0x58);
            const auto first = read64(base + 0x20), second = read64(base + 0x28);
            if (sctlr == UINT32_MAX || route == UINT32_MAX || format == UINT32_MAX || fsr == UINT32_MAX ||
                tcr == UINT32_MAX || id == UINT32_MAX || first == UINT64_MAX || second == UINT64_MAX) return Failed;
            if (sctlr || route || format || first || second || referenced[i] || SMMU::contextFault(fsr)) {
                const unsigned ownerASID = (!(format & 1) && !(tcr & 0x80000000)) ? id & 0xff : unsigned(first >> 48);
                reservedVMIDs[route & 0xff] = true;
                if (ownerASID < 256) reservedASIDs[ownerASID] = true;
                continue;
            }
            if (bank != Stage1Banks) continue;
            bank = i;
            priorCBAR = route; priorCBA2R = format;
        }
        if (bank == Stage1Banks) return NotReady;
        for (unsigned i = 0x80; i < 0xff && (!asid || !vmid); ++i) {
            if (!asid && !reservedASIDs[i]) asid = i;
            if (!vmid && !reservedVMIDs[i]) vmid = i;
        }
        if (!asid || !vmid) return NotReady;
        for (unsigned i = 0; i < sizeof(priorBank) / sizeof(priorBank[0]); ++i) {
            priorBank[i] = read(cb() + BankRegisters[i]);
            if (priorBank[i] == UINT32_MAX) return Failed;
        }
        return OK;
    }

    Status configure() {
        auto *memory = provider->getDeviceMemoryWithIndex(1);
        if (!memory || memory->getPhysicalAddress() != ANOC2Base || memory->getLength() != ANOC2Length)
            return Invalid;
        mapping = provider->mapDeviceMemoryWithIndex(1,kIOMapInhibitCache);
        if (!mapping || !mapping->getVirtualAddress() || mapping->getLength() != ANOC2Length) return NotReady;
        registers = reinterpret_cast<volatile uint8_t *>(mapping->getVirtualAddress());
        control = read(0);
        if (!(control & (1u << 10))) return Unsupported; // Unmatched stream transactions fault.
        auto status = select();
        if (status != OK) return status;
        status = context.configure(ANOC2Length,bank,asid,InputBits,OutputBits,streams,2,vmid);
        if (status != OK) return status;
        status = engine.initialize(InputBits,IOVAStart,IOVAEnd);
        if (status != OK) return status;
        status = tables.initialize(InputBits,OutputBits);
        if (status != OK) return status;
        if (read(cb()) || read64(cb() + 0x20) || read64(cb() + 0x28) ||
            read(cbar(bank)) != priorCBAR || read(cba2r(bank)) != priorCBA2R) return Busy;
        status = context.attachPolled(tables.root());
        if (status != OK) return contextFailure("attach-context",status);
        status = engine.begin();
        if (status == OK) {
            uint32_t topology[] = {bank,asid,vmid,streams[0].slot,streams[1].slot};
            provider->setProperty("WLANMapperContext",topology,sizeof(topology));
            running = true;
        }
        return status;
    }

    Status blockOwnedStreams() {
        const auto status = accessible();
        if (status != OK) return noteFailure("access-check",status,0,control,read(0));
        for (unsigned i = 0; i < sizeof(streams) / sizeof(streams[0]); ++i) {
            const auto &stream = streams[i];
            const uint32_t offset = 0xc00 + 4 * stream.slot;
            const uint32_t match = 0x800 + 4 * stream.slot;
            const auto smr = read(match);
            const auto route = read(offset);
            if (smr != 0 && smr != stream.id && smr != (ValidStream | stream.id))
                return noteFailure("block-stream-match",Denied,match,ValidStream | stream.id,smr);
            if ((route & StreamType) == FaultStream) continue;
            if ((route & StreamRoute) != bank)
                return noteFailure("block-stream-owner",Denied,offset,bank,route);
            // Restore this group's verified reset route, including the inactive
            // context selector. A failed write never tries the BYPASS encoding.
            const auto expected = (route & ~StreamRoute) | (priorS2CR[i] & StreamRoute);
            write(offset,expected);
            barrier();
            const auto blocked = read(offset);
            if ((blocked & StreamRoute) != (expected & StreamRoute))
                return noteFailure("block-stream-fault",Failed,offset,expected,blocked);
        }
        return isolated();
    }

    Status isolateRoot(uint64_t epoch) {
        if (!epoch || (isolatedEpoch && isolatedEpoch != epoch)) return Invalid;
        if (detachedRoot) {
            const auto status = rootDetached();
            return status == OK ? status : contextFailure("verify-detached-root",status);
        }
        if (!context.hasHardwareOwnership()) return OK;
        running = false;
        auto status = blockOwnedStreams();
        if (status != OK) return status;
        status = context.detach();
        if (status != OK) return contextFailure("detach-context",status);
        status = engine.isolate();
        if (status == OK) { detachedRoot = true; isolatedEpoch = epoch; }
        return status == OK ? status : contextFailure("retire-mappings",status);
    }

    Status retire(uint64_t epoch) {
        if (engine.count()) return noteFailure("mapped-buffers-remain",Busy);
        if (restoredStreams == 2) return OK;
        if (!restoreBank) {
            auto status = isolateRoot(epoch);
            if (status != OK) return status;
            status = tables.destroy();
            if (status != OK) return contextFailure("destroy-tables",status);
            if (!context.hasHardwareOwnership()) { restoredStreams = 2; return OK; }
            restoreBank = true;
        }
        if (accessible() != OK || read(cb()) || read64(cb() + 0x20) || read64(cb() + 0x28))
            return noteFailure("verify-bank-disabled",Failed);
        for (unsigned slot = 0; slot < StreamGroups; ++slot) {
            const auto smr = read(0x800 + 4 * slot), route = read(0xc00 + 4 * slot);
            if (smr == UINT32_MAX || route == UINT32_MAX) return noteFailure("read-stream-routes",Failed);
            if ((smr & ValidStream) && !(route & StreamType) && (route & 0xff) == bank)
                return noteFailure("restore-bank-owner",Busy,0xc00 + 4 * slot,FaultStream,route);
        }
        for (unsigned i = 0; i < sizeof(priorBank) / sizeof(priorBank[0]); ++i) {
            const auto status = restoreRegister("restore-bank",cb() + BankRegisters[i],priorBank[i]);
            if (status != OK) return status;
        }
        auto status = restoreRegister("restore-cbar",cbar(bank),priorCBAR);
        if (status != OK) return status;
        status = restoreRegister("restore-cba2r",cba2r(bank),priorCBA2R);
        if (status != OK) return status;
        for (; restoredStreams < 2; ++restoredStreams) {
            const auto &stream = streams[restoredStreams];
            const auto match = 0x800 + 4 * stream.slot, route = 0xc00 + 4 * stream.slot;
            const auto smr = read(match), s2cr = read(route);
            if (smr && smr != (ValidStream | stream.id))
                return noteFailure("restore-stream-match",Denied,match,ValidStream | stream.id,smr);
            if ((s2cr & StreamType) != FaultStream)
                return noteFailure("restore-stream-route",Denied,route,FaultStream,s2cr);
            status = restoreRegister("restore-stream-match",match,0);
            if (status != OK) return status;
            status = restoreRegister("restore-stream-route",route,priorS2CR[restoredStreams]);
            if (status != OK) return status;
        }
        return OK;
    }
};

WLAN::Result WLANMapper::create(IOService *provider,WLANMapper *&out) {
    if (!provider || out || provider->getDeviceMemoryCount() != 2) return WLAN::Result::Invalid;
    auto *mapper = new WLANMapper;
    if (!mapper || !mapper->init()) {
        OSSafeReleaseNULL(mapper);
        return WLAN::Result::NotReady;
    }
    mapper->state = new State(provider);
    if (!mapper->state || !mapper->state->lock || !mapper->attach(provider)) {
        mapper->release();
        return WLAN::Result::NotReady;
    }
    mapper->state->attached = true;
    // Transfer the reference before touching MMIO so a failed stage-1
    // transaction remains owned until the platform can prove isolation.
    out = mapper;
    if (!mapper->start(provider)) return result(mapper->state->last);
    return WLAN::Result::Success;
}
bool WLANMapper::start(IOService *provider) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
    static_assert(sizeof(IOMapper) == 208 && __builtin_offsetof(WLANMapper,fIsSystem) == 200,
        "XNU per-device IOMapper ABI");
#pragma clang diagnostic pop
    fIsSystem = false;
    const bool ok = IOMapper::start(provider);
    state->started = ok;
    if (!ok) IOService::stop(provider);
    return ok;
}
bool WLANMapper::initHardware(IOService *provider) {
    if (!state || provider != state->provider || !state->lock) return false;
    state->last = state->configure();
    provider->setProperty("WLANMapperStatus",uint32_t(state->last),32);
    return state->last == OK;
}
WLAN::Result WLANMapper::isolate(uint64_t epoch) {
    if (!state || !state->lock) return WLAN::Result::NotReady;
    IOLockLock(state->lock);
    const auto status = state->isolateRoot(epoch);
    IOLockUnlock(state->lock);
    return result(status);
}
WLAN::Result WLANMapper::shutdown(uint64_t epoch) {
    if (!state) return WLAN::Result::Success;
    auto &s = *state;
    if (!s.lock) return WLAN::Result::NotReady;
    IOLockLock(s.lock);
    const auto status = s.retire(epoch);
    IOLockUnlock(s.lock);
    if (status != OK) return result(status);
    if (s.started) { IOService::stop(s.provider); s.started = false; }
    if (s.attached) { detach(s.provider); s.attached = false; }
    s.provider->removeProperty("WLANMapperContext");
    return WLAN::Result::Success;
}
IOReturn WLANMapper::iovmMapMemory(IOMemoryDescriptor *memory,uint64_t offset,uint64_t length,uint32_t options,
    const IODMAMapSpecification *spec,IODMACommand *command,const IODMAMapPageList *list,uint64_t *address,uint64_t *bytes) {
    if (address) *address = 0;
    if (bytes) *bytes = 0;
    if (!state || !state->lock || !address || !bytes || !memory || !command || !length || length > 1024 * 1024 ||
        offset > memory->getLength() || length > memory->getLength() - offset || !(options & 3) ||
        (options & ~uint32_t(3 | kIODMAMapPageListFullyOccupied))) return kIOReturnUnsupported;
    if (spec) {
        if (spec->options) return kIOReturnUnsupported;
        for (auto value : spec->resvA) if (value) return kIOReturnBadArgument;
        for (auto value : spec->resvB) if (value) return kIOReturnBadArgument;
    }
    if (list && (offset || !list->pageList || !list->pageListCount || list->pageOffset >= PAGE_SIZE ||
        length > uint64_t(list->pageListCount) * PAGE_SIZE - list->pageOffset)) return kIOReturnBadArgument;
    PhysicalSource reader{memory,list};
    SMMU::PhysicalPages<PhysicalSource> source(reader);
    if (source.initialize(offset,length,PAGE_SHIFT) != OK) return kIOReturnBadArgument;
    auto &s = *state;
    IOLockLock(s.lock);
    auto status = s.running ? s.context.check() : NotReady;
    if (status == OK) {
        status = NotReady;
        for (auto &record : s.records) {
            if (record.identity) continue;
            const auto requested = spec && spec->numAddressBits ? spec->numAddressBits : InputBits;
            const auto bits = requested < InputBits ? requested : InputBits;
            status = s.engine.map(reinterpret_cast<uintptr_t>(memory),reinterpret_cast<uintptr_t>(command),length,
                source.pageOffset(),spec ? spec->alignment : 0,bits,options & 3,source,record);
            if (status == OK) { *address = record.address; *bytes = record.length; }
            break;
        }
    }
    IOLockUnlock(s.lock);
    return native(status);
}
IOReturn WLANMapper::iovmUnmapMemory(IOMemoryDescriptor *memory,IODMACommand *command,uint64_t address,uint64_t bytes) {
    if (!state || !state->lock || !memory || !command) return kIOReturnBadArgument;
    auto &s = *state;
    IOLockLock(s.lock);
    auto status = Invalid;
    const auto m = reinterpret_cast<uintptr_t>(memory), c = reinterpret_cast<uintptr_t>(command);
    for (auto &record : s.records) {
        if (!record.identity || record.memory != m || record.command != c || record.address != address || record.length != bytes) continue;
        if (s.engine.retired(m,c,address,bytes) && s.rootDetached() == OK) status = s.engine.acknowledge(record.identity,m,c);
        else status = s.engine.unmap(m,c,address,bytes);
        if (status == OK) record = {};
        break;
    }
    IOLockUnlock(s.lock);
    return native(status);
}
uint64_t WLANMapper::mapToPhysicalAddress(uint64_t address) {
    if (!state || !state->lock) return 0;
    auto &s = *state;
    IOLockLock(s.lock);
    uint64_t physical = 0;
    unsigned access = 0;
    if (!s.running || s.context.check() != OK || s.tables.translate(address,physical,access) != OK) physical = 0;
    IOLockUnlock(s.lock);
    return physical;
}
void WLANMapper::free() {
    if (state && state->context.hasHardwareOwnership() && state->restoredStreams != 2) {
        IOLog("QcomWLAN: ANOC2 context still owns DMA tables\n");
        return;
    }
    delete state;
    state = nullptr;
    IOMapper::free();
}
