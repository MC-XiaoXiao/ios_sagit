// SPDX-License-Identifier: GPL-2.0-only
#include "BasebandSecureIO.h"
#include "BasebandSecure.h"
#include "BasebandRFSABuffer.h"
#include <SecureMonitorAction.h>
#include <IOBufferAllocation.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSString.h>
#include "../../security/QcomSCM/SMCCC.h"

namespace Baseband {
namespace {
// XNU's native page is 16 KiB. Retain/check the whole allocation, even though
// SCM's descriptor wire format consumes only its leading bytes.
constexpr uint64_t CommandBytes = 16384;
constexpr uint64_t RFSABufferBytes = 0x200000, PhysicalLimit = uint64_t(1) << 32;
constexpr uint64_t PageAligned32Bit = 0xffffc000;
constexpr Region ReservedRMTFS{0x88f00000, 0x200000};
struct Monitor {
    uint8_t *data;
    uint64_t address;
    void smc(Secure::Registers &frame) {
        QcomSecure::Registers native{};
        for (unsigned i = 0; i < 8; ++i) native.x[i] = frame.x[i];
        QcomSecure::smc(native);
        for (unsigned i = 0; i < 8; ++i) frame.x[i] = native.x[i];
    }
    void delayMS(unsigned ms) { IOSleep(ms); }
    bool publish(const void *p, uint64_t pa, size_t bytes) {
        if (p != data || pa != address || bytes != Secure::ScratchBytes) return false;
        // The common allocator maps this as Normal Non-Cacheable memory.
        // Device memory would fault on unaligned ELF/SCM protocol fields.
        __asm__ volatile("dsb sy" ::: "memory"); return true;
    }
};
Result status(IOReturn r) {
    switch (r) {
    case kIOReturnSuccess: return Result::OK;
    case kIOReturnNotResponding: case kIOReturnOffline: return Result::Quarantined;
    case kIOReturnNoMemory: return Result::NoMemory;
    case kIOReturnUnsupported: return Result::Unsupported;
    case kIOReturnNotReady: case kIOReturnNotAttached: return Result::NotReady;
    default: return Result::IO;
    }
}
}
struct NativeAssignment::Context {
    IOService *owner, *scm;
    IOBufferMemoryDescriptor *memory;
    IOBufferMemoryDescriptor *rfsaMemory = nullptr;
    BootLayout layout;
    Monitor monitor;
    Secure::Assignment<Monitor> transport;
    RFSA::Buffer<Context> rfsa{*this};
    bool pinned = false;
    bool probing = false;
    bool confirming = false;
    bool rmtfsScope = false;
    Region region{};
    Ownership from = Ownership::Unknown, to = Ownership::Unknown;
    uint32_t hostPermissions = 7;
    Result result = Result::NotReady;
    Context(IOService *o, IOService *s, IOBufferMemoryDescriptor *m, uint64_t pa, const BootLayout &l)
        : owner(o), scm(s), memory(m), layout(l), monitor{static_cast<uint8_t *>(m->getBytesNoCopy()), pa},
          transport(monitor, monitor.data, pa) { owner->retain(); scm->retain(); }
    static int32_t run(void *pointer) {
        auto &c = *static_cast<Context *>(pointer);
        c.result = c.probing ? c.transport.probe() :
            c.transport.change(c.region, c.from, c.to, c.confirming, c.hostPermissions);
        return c.result == Result::Quarantined ? kIOReturnNotResponding : kIOReturnSuccess;
    }
    Result call() {
        if (pinned) return Result::Quarantined;
        SecureMonitorAction::Request action;
        action.action = run; action.context = this;
        const auto r = scm->callPlatformFunction(SecureMonitorAction::Function, true, &action, owner, nullptr, nullptr);
        if (r != kIOReturnSuccess) {
            result = status(r);
            if (result == Result::Quarantined) pinned = true;
        }
        if (transport.quarantined()) pinned = true;
        if (pinned) {
            owner->setProperty("BasebandSCMQuarantined", true);
            return Result::Quarantined;
        }
        return result;
    }
    bool fixedRMTFS(const Region &target) const {
        return target.address == ReservedRMTFS.address && target.bytes == ReservedRMTFS.bytes;
    }
    bool admitted(const Region &target) const {
        const Region regions[] = {layout.modem, layout.mba, layout.metadata};
        for (const auto &r : regions) if (target.address == r.address && target.bytes == r.bytes) return true;
        return rmtfsScope && fixedRMTFS(target);
    }
    Result change(const Region &target, Ownership current, Ownership next, bool confirm, uint32_t permissions) {
        probing = false; confirming = confirm;
        region = target; from = current; to = next; hostPermissions = permissions;
        return call();
    }
    void pinRFSA() {
        pinned = true;
        owner->setProperty("BasebandRFSAQuarantined", true);
    }
    bool completeRFSA() {
        if (rfsaMemory->complete(kIODirectionInOut) != kIOReturnSuccess) return false;
        OSSafeReleaseNULL(rfsaMemory);
        return true;
    }
    Result allocateRFSA(Region &target) {
        // Normal Non-Cacheable keeps the host and MPSS views coherent; the
        // barrier below completes write-combined stores before SCM shares it.
        auto *m = IOKitMemory::allocateBuffer(IOKitMemory::bufferOptions(false, true), RFSABufferBytes,
                                             CommandBytes, PageAligned32Bit);
        if (!m) return Result::NoMemory;
        const auto prepared = m->prepare(kIODirectionInOut);
        if (prepared != kIOReturnSuccess) {
            m->release();
            return Result::NoMemory;
        }
        rfsaMemory = m;
        IOByteCount length = 0;
        const uint64_t address = m->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
        bool valid = address && !(address & (CommandBytes - 1)) && length >= RFSABufferBytes &&
            range(address, RFSABufferBytes, PhysicalLimit);
        const Region reserved[] = {layout.modem, layout.mba, layout.metadata,
            {monitor.address, CommandBytes}, ReservedRMTFS};
        for (const auto &r : reserved) valid &= !overlaps(address, RFSABufferBytes, r.address, r.bytes);
        if (!valid) return completeRFSA() ? Result::Invalid : Result::Quarantined;
        bzero(m->getBytesNoCopy(), RFSABufferBytes);
        __asm__ volatile("dsb sy" ::: "memory");
        target = {address, RFSABufferBytes};
        return Result::OK;
    }
    Result changeRFSA(const Region &target, bool share) {
        // The only callers are the buffer's acquire/retire paths. The public
        // assign() admits only firmware regions and the fixed RMTFS scope.
        return share ? change(target, Ownership::Host, Ownership::Shared, false, 6) :
                       change(target, Ownership::Shared, Ownership::Host, false, 7);
    }
    Result rfsaBytes(uint64_t address, size_t bytes, uint8_t *&out) const {
        if (pinned) return Result::Quarantined;
        const auto *active = rfsa.activeRegion();
        if (!active || !rfsaMemory) return Result::NotReady;
        if (!bytes || address < active->address || !range(address - active->address, bytes, active->bytes))
            return Result::Invalid;
        out = static_cast<uint8_t *>(rfsaMemory->getBytesNoCopy()) + (address - active->address);
        return Result::OK;
    }
};
NativeAssignment::~NativeAssignment() {
    // An unresolved monitor transaction can retain command physical memory.
    // Keep the entire context and its owner alive if cleanup is unproven.
    close();
}
bool NativeAssignment::quarantined() const { return context && context->pinned; }
Result NativeAssignment::bind(IOService *owner, IOService *scm, const BootLayout &admitted, bool rmtfs) {
    if (context || !owner || !scm || !owner->metaCast("QcomBaseband") ||
        !scm->metaCast("QcomSCM") || !admitted.valid()) return Result::Invalid;
    auto *onub = owner->getProvider(), *snub = scm->getProvider();
    if (!onub || !snub || onub->getProvider() != snub->getProvider()) return Result::Invalid;
    auto *convention = OSDynamicCast(OSString, scm->getProperty("SecureFirmwareConvention"));
    if (!convention || (!convention->isEqualTo("smc64") && !convention->isEqualTo("smc32")))
        return Result::Unsupported;
    auto *memory = IOKitMemory::allocateBuffer(IOKitMemory::bufferOptions(false, true), CommandBytes, CommandBytes, PageAligned32Bit);
    if (!memory) return Result::NoMemory;
    if (memory->prepare(kIODirectionInOut) != kIOReturnSuccess) { memory->release(); return Result::NoMemory; }
    IOByteCount length = 0;
    const uint64_t pa = memory->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    const Region regions[] = {admitted.modem, admitted.mba, admitted.metadata};
    bool valid = pa && !(pa & (CommandBytes - 1)) && range(pa, CommandBytes, PhysicalLimit) && length >= CommandBytes;
    for (const auto &r : regions) valid &= !overlaps(r.address, r.bytes, pa, CommandBytes);
    if (rmtfs) valid &= !overlaps(ReservedRMTFS.address, ReservedRMTFS.bytes, pa, CommandBytes);
    if (!valid) { memory->complete(); memory->release(); return Result::Invalid; }
    context = new Context(owner, scm, memory, pa, admitted);
    if (!context) { memory->complete(); memory->release(); return Result::NoMemory; }
    context->rmtfsScope = rmtfs;
    return Result::OK;
}
Result NativeAssignment::probe() {
    if (!context) return Result::NotReady;
    context->probing = true; return context->call();
}
Result NativeAssignment::assign(const Region &region, Ownership from, Ownership to) {
    if (!context) return Result::NotReady;
    if (!context->admitted(region)) return Result::Invalid;
    return context->change(region, from, to, false, context->fixedRMTFS(region) ? 6 : 7);
}
Result NativeAssignment::confirmHost(const Region &region) {
    if (!context) return Result::NotReady;
    if (!context->admitted(region)) return Result::Invalid;
    return context->change(region, Ownership::Host, Ownership::Host, true, context->fixedRMTFS(region) ? 6 : 7);
}
Result NativeAssignment::acquireRFSA(Region &region) {
    region = {};
    if (!context) return Result::NotReady;
    if (context->pinned) return Result::Quarantined;
    if (context->rmtfsScope) return Result::Unsupported;
    return context->rfsa.acquire(region);
}
bool NativeAssignment::rfsaReady() const {
    return context && !context->pinned && context->rfsa.activeRegion();
}
Result NativeAssignment::readRFSA(uint64_t physical, void *out, size_t bytes) const {
    if (!context) return Result::NotReady;
    if (!out) return Result::Invalid;
    uint8_t *data = nullptr;
    const auto r = context->rfsaBytes(physical, bytes, data);
    if (r != Result::OK) return r;
    __asm__ volatile("dmb oshld" ::: "memory");
    memcpy(out, data, bytes);
    return Result::OK;
}
Result NativeAssignment::writeRFSA(uint64_t physical, const void *in, size_t bytes) {
    if (!context) return Result::NotReady;
    if (!in) return Result::Invalid;
    uint8_t *data = nullptr;
    const auto r = context->rfsaBytes(physical, bytes, data);
    if (r != Result::OK) return r;
    memcpy(data, in, bytes);
    __asm__ volatile("dsb oshst" ::: "memory");
    return Result::OK;
}
Result NativeAssignment::retireRFSA(bool remoteStopped) {
    if (!context || !context->rfsaMemory) return Result::OK;
    if (context->pinned) return Result::Quarantined;
    return context->rfsa.retire(remoteStopped);
}
bool NativeAssignment::close() {
    if (!context) return true;
    if (context->rfsaMemory) return false;
    if (context->pinned || context->memory->complete(kIODirectionInOut) != kIOReturnSuccess) {
        context->pinned = true; return false;
    }
    context->memory->release(); context->scm->release(); context->owner->release();
    delete context; context = nullptr; return true;
}
} // namespace Baseband
