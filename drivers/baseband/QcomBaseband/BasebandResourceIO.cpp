// SPDX-License-Identifier: GPL-2.0-only
#include "BasebandResourceIO.h"
#include "BasebandHaltIO.h"
#include <IOKit/IOLib.h>

namespace Baseband {
struct NativeResources::Context {
    IOService *owner, *bus;
    HaltIO registers;
    AXI::Controller<HaltIO> axi{registers};
    bool allowColdReset;
    ResourceLease<Context> lease;
    bool pinned = false;
    Context(IOService *o, IOService *b, const ResourcePolicy &p, bool coldReset)
        : owner(o), bus(b), allowColdReset(coldReset), lease(*this, p, coldReset) {
        owner->retain(); bus->retain();
    }
    ~Context() { bus->release(); owner->release(); }
    Result cold() { return axi.cold(); }
    Result heldReset() { return axi.heldReset(); }
    Result reset(bool asserted) {
        auto r = registers.reset(asserted);
        if (r != Result::OK) return r;
        bool state = !asserted;
        r = registers.resetState(state);
        if (r != Result::OK || state != asserted) return Result::Quarantined;
        if (!asserted) owner->setProperty("BasebandBootStep","mss-active-clocks");
        return Result::OK;
    }
    Result request(ClockController::Controller kind, ClockController::Operation op,
                   uint32_t id, uint64_t &value, unsigned flags) {
        using namespace ClockController;
        auto r = targeted(kind, op, id, value, BasebandConsumer, flags);
        const auto status = bus->callPlatformFunction(Function, false, &r.request, nullptr, nullptr, nullptr);
        if (status != kIOReturnSuccess) {
            owner->setProperty("BasebandFailedClockOperation",uint32_t(op),32);
            owner->setProperty("BasebandFailedClockID",id,32);
            owner->setProperty("BasebandFailedClockStatus",uint32_t(status),32);
        }
        if (!valid(r.request) || r.request.version != 2 || r.request.size != sizeof(r) || r.controller != kind ||
            r.request.operation != op || r.request.id != id || r.consumer != BasebandConsumer || r.flags != flags)
            return Result::Quarantined;
        switch (status) {
        case kIOReturnSuccess: value = r.request.value; return Result::OK;
        case kIOReturnUnsupported: case kIOReturnNotPermitted: return Result::Unsupported;
        case kIOReturnBadArgument: return Result::Invalid;
        case kIOReturnNotReady: case kIOReturnNotAttached: return Result::NotReady;
        case kIOReturnBusy: return Result::Busy;
        case kIOReturnNoMemory: case kIOReturnNoResources: return Result::NoMemory;
        case kIOReturnTimeout: return Result::Timeout;
        default: return Result::Quarantined;
        }
    }
};
NativeResources::~NativeResources() { close(); }
bool NativeResources::quarantined() const {
    return context && (context->pinned || context->axi.quarantined() || context->lease.quarantined());
}
Result NativeResources::result(Result r) {
    if (context && (r == Result::Quarantined || quarantined())) {
        context->pinned = true;
        context->owner->setProperty("BasebandResourcesQuarantined", true);
        return Result::Quarantined;
    }
    return r;
}
Result NativeResources::bind(IOService *owner, const ResourcePolicy &policy) {
    if (context || !owner || !owner->metaCast("QcomBaseband") || !policy.valid()) return Result::Invalid;
    auto *provider = owner->getProvider();
    if (!provider || !provider->getProvider()) return Result::Invalid;
    context = new Context(owner, provider->getProvider(), policy, provider->getProperty("qcom,allow-mss-cold-reset"));
    if (!context) return Result::NoMemory;
    if (!context->registers.bind(owner)) { close(); return Result::Invalid; }
    return Result::OK;
}
Result NativeResources::cold() { return !context ? Result::NotReady : result(context->cold()); }
Result NativeResources::preflight() {
    return context ? result(context->axi.preflight(context->allowColdReset)) : Result::NotReady;
}
Result NativeResources::acquire() { return !context ? Result::NotReady : result(context->lease.acquire()); }
Result NativeResources::validate() { return !context ? Result::NotReady : result(context->lease.validate()); }
Result NativeResources::deassertReset() {
    if (!context) return Result::NotReady;
    auto r = context->lease.activate();
    if (r != Result::OK || !context->allowColdReset) return result(r);
    // Use the now-clocked TCSR port status to admit the cold Q6 boot.
    context->owner->setProperty("BasebandBootStep","mss-axi-idle");
    uint32_t port = 0;
    r = context->axi.waitIdle(port);
    if (r != Result::OK) context->owner->setProperty("BasebandFailedAXIPort",port,32);
    return result(r);
}
Result NativeResources::quiesceAndReset() {
    if (!context || !context->lease.ready()) return Result::NotReady;
    const auto r = validate();
    if (r != Result::OK) return r;
    // Before interfaces are enabled the Q6 boot sequence has not run, or
    // activate() already reset it after a failed gate operation.
    return result(context->lease.interfacesReady() ? context->axi.quiesceAndReset() : context->axi.heldReset());
}
Result NativeResources::release() {
    return !context ? Result::NotReady : quarantined() ? Result::Quarantined : result(context->lease.release());
}
bool NativeResources::close() {
    if (!context) return true;
    // No implicit hardware shutdown from a destructor: only the Boot owner
    // can order reset/drain, memory reclamation, then vote/clock release.
    if (quarantined() || context->lease.held()) return false;
    delete context; context = nullptr; return true;
}
} // namespace Baseband
