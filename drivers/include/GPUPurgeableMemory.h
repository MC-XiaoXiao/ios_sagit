// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include <stdint.h>

namespace GPU { namespace Purgeable {
constexpr uint32_t Version=1,Selector=0x100c,PolicySelector=0x100d;
enum State : uint32_t { KeepCurrent=1,NonVolatile,Volatile,Empty };
enum class Phase : uint32_t { Resident,Suspended,Faulted };
enum class Result : uint32_t { Success,Deferred,Unsupported,Fault };
enum class Stage : uint32_t {
    None,ParkArm,DMAComplete,DMAClear,ParkProof,MemoryComplete,VMQuery,VMSet,VMLock,
    MemoryPrepare,ZeroFillPublish,DMASet,DMAPrepare,Segments,PhysicalIndex,MappingValidation,PageCounts
};
enum Flags : uint32_t { Eligible=1,Resident=2,Pending=4,Faulted=8,Untracked=16,CountsValid=32 };
struct Request {uint32_t version=Version,resource=0,state=KeepCurrent,reserved=0;};
struct Snapshot {
    uint32_t version=Version,bytes=sizeof(Snapshot),previous=NonVolatile,current=NonVolatile,flags=0,reserved=0;
    uint32_t lastFailureStage=0,lastBackendError=0;
    uint64_t address=0,allocationBytes=0,epoch=0,suspends=0,restores=0,vmFailures=0,deferrals=0;
    uint64_t residentPages=0,dirtyPages=0,pageBytes=0;
};
static_assert(sizeof(Request)==16 && sizeof(Snapshot)==112,"purgeable storage wire layout");
inline bool valid(const Request &r) {return r.version==Version && r.resource && !r.reserved && r.state>=KeepCurrent && r.state<=Empty;}
inline void increment(uint64_t &value) {if(value!=UINT64_MAX)++value;}

// The native gate owns this state. Hooks perform real VM/DMA operations; this
// class never treats a logical Empty, a fence admission or an unmap attempt
// as proof that storage has been reclaimed. IDs and virtual addresses belong
// to the root allocation and remain fixed across every successful transition.
class Lifecycle {
    Phase phase_=Phase::Resident;
    uint32_t state_=NonVolatile;
    bool eligible_=false;
    uint64_t epoch_=0,suspends_=0,restores_=0,vmFailures_=0,deferrals_=0;
public:
    Phase phase() const {return phase_;}
    uint32_t state() const {return state_;}
    bool eligible() const {return eligible_;}
    bool pending() const {return eligible_ && phase_==Phase::Resident && state_!=NonVolatile;}
    bool gpuReady() const {return phase_==Phase::Resident && (!eligible_ || state_==NonVolatile);}
    void enable() {eligible_=true;}
    void fault() {phase_=Phase::Faulted;}
    void snapshot(Snapshot &out) const {
        out.current=state_;out.epoch=epoch_;out.suspends=suspends_;out.restores=restores_;
        out.vmFailures=vmFailures_;out.deferrals=deferrals_;
        out.flags=(eligible_?Eligible:0)|(phase_==Phase::Resident?Resident:0)|
            (pending()?Pending:0)|(phase_==Phase::Faulted?Faulted:0);
    }
    template<class Hooks> Result change(uint32_t wanted,Hooks &hooks,uint32_t &previous) {
        previous=state_;
        if(!eligible_ || wanted<KeepCurrent || wanted>Empty)return Result::Unsupported;
        if(phase_==Phase::Faulted)return Result::Fault;
        if(phase_==Phase::Suspended) {
            uint32_t current=0;
            if(!hooks.vm(KeepCurrent,current) || current<NonVolatile || current>Empty) {
                increment(vmFailures_);return Result::Deferred;
            }
            // VM can discard a volatile allocation without a driver callback.
            if(current==Empty)state_=Empty;
            previous=state_;
        }
        if(wanted==KeepCurrent)return Result::Success;
        if(wanted==NonVolatile) {
            if(phase_==Phase::Suspended) {
                if(!hooks.idle() || !hooks.ready()) {increment(deferrals_);return Result::Deferred;}
                uint32_t prior=0;
                if(!hooks.vm(NonVolatile,prior)) {increment(vmFailures_);return Result::Deferred;}
                if(prior<NonVolatile || prior>Empty) {fault();return Result::Fault;}
                if(prior==Empty)state_=Empty;
                previous=state_;
                // A successful VM lock does not authorize any DMA. Repin and
                // verify the original reserved VA before publishing Resident.
                const auto restored=hooks.restore();
                if(restored==Result::Deferred){increment(deferrals_);return Result::Deferred;}
                if(restored!=Result::Success) {fault();return Result::Fault;}
                phase_=Phase::Resident;increment(restores_);increment(epoch_);
            }
            state_=NonVolatile;return Result::Success;
        }
        state_=state_==Empty && wanted==Volatile?Empty:wanted;
        if(phase_==Phase::Resident) {
            if(!hooks.idle() || !hooks.ready()) {increment(deferrals_);return Result::Deferred;}
            // complete() may consume its preparation even on error. A failed
            // attempt stays sticky and retains backing; never retry it here.
            if(!hooks.suspend()) {fault();return Result::Fault;}
            phase_=Phase::Suspended;increment(suspends_);increment(epoch_);
        }
        uint32_t prior=0;
        if(!hooks.vm(state_,prior)) {
            increment(vmFailures_);
            // Restore the VM lock before restoring a GPU mapping. If either
            // step is uncertain, keep the unmapped allocation quarantined.
            if(!hooks.vm(NonVolatile,prior)) {fault();return Result::Fault;}
            const auto restored=hooks.restore();
            if(restored==Result::Deferred){increment(deferrals_);return Result::Deferred;}
            if(restored!=Result::Success) {fault();return Result::Fault;}
            phase_=Phase::Resident;increment(restores_);increment(epoch_);
            increment(deferrals_);return Result::Deferred;
        }
        if(prior==Empty)state_=Empty;
        return Result::Success;
    }
};

enum class Visit { Keep,Remove,Stop };
// Own only backing roots, never Family resources/devices. An extra deferred
// reference has a separate byte budget even after the native resource ID is
// deleted and its ordinary client allocation charge has been returned.
template<class Buffer,unsigned Capacity,uint64_t ByteLimit> class Deferred {
    static_assert(Capacity>0,"deferred root capacity");
    Buffer *entries_[Capacity]{};
    unsigned cursor_=0,count_=0;
    uint64_t bytes_=0;
    void removeAt(unsigned index) {
        auto *buffer=entries_[index];entries_[index]=nullptr;
        --count_;bytes_-=buffer->length;buffer->release();
    }
public:
    Deferred()=default;
    Deferred(const Deferred &)=delete;
    Deferred &operator=(const Deferred &)=delete;
    unsigned count() const {return count_;}
    uint64_t bytes() const {return bytes_;}
    bool insert(Buffer *buffer) {
        if(!buffer || !buffer->length)return false;
        for(auto *entry:entries_)if(entry==buffer)return true;
        if(buffer->length>ByteLimit-bytes_)return false;
        for(auto &entry:entries_)if(!entry) {
            buffer->retain();entry=buffer;bytes_+=buffer->length;++count_;return true;
        }
        return false;
    }
    bool remove(Buffer *buffer) {
        for(unsigned i=0;i<Capacity;++i)if(entries_[i]==buffer && buffer){removeAt(i);return true;}
        return false;
    }
    template<class Callback> void reap(unsigned budget,Callback callback) {
        unsigned visited=0;
        for(unsigned scanned=0;scanned<Capacity && visited<budget;++scanned) {
            const auto index=cursor_;cursor_=(cursor_+1)%Capacity;
            auto *buffer=entries_[index];if(!buffer)continue;++visited;
            const auto action=callback(buffer);
            if(action==Visit::Stop)return;
            if(action==Visit::Remove)removeAt(index);
        }
    }
    // Caller proves stop/retirement before draining; the buffer's existing
    // DMA failure checks still retain backing if that proof is insufficient.
    void drain() {for(unsigned i=0;i<Capacity;++i)if(entries_[i])removeAt(i);}
};
} }
