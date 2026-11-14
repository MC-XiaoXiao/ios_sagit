// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "AdrenoPreemptionProbe.h"

namespace Adreno {
namespace PriorityRings {
constexpr unsigned Count=4,Page=4096,RecordPages=17;
constexpr unsigned Roots=68*Page,MMU=69*Page,Control=70*Page;
constexpr unsigned Fence=98*Page,Bytes=102*Page;
constexpr uint32_t Guard=0x7b19a3d5;
// Linux A5xx arms its production preemption watchdog for 10000 ms. The
// CP-only boot probe's 100 ms budget cannot bound an executing user IB.
constexpr uint64_t SwitchTimeoutNS=10000000000ull;
constexpr unsigned record(unsigned i){return i*RecordPages*Page;}
constexpr unsigned ring(unsigned i){return (71+(i-1)*9)*Page;}
constexpr unsigned cursor(unsigned i){return Roots+i*16;}
constexpr unsigned counter(unsigned i){return Control+i*64;}
constexpr unsigned readPointer(unsigned i){return Control+256+i*8;}
constexpr unsigned idleGate(unsigned i){return Control+320+i*8;}
constexpr unsigned fence(unsigned i){return Fence+(i-1)*Page;}
static_assert(readPointer(3)+8<=idleGate(0) && idleGate(3)+8<=Control+Page,"idle gates use the existing control page");
static_assert(record(3)+65536<Roots && ring(3)+RingDwords*4<Fence && fence(3)+Page<Bytes,"disjoint priority banks and guards");
// KGSL d152ec623891d141ad5231ef5033c068e82ba1b1: separate privileged
// pagetable_desc, written by CP after TABLE_UPDATE, not CPU submission state.
template<class Tables,class Pages> MMUStatus mapPrivate(Tables &tables,uint64_t address,Pages &pages) {
    struct Slice {Pages &source;unsigned first;MMUStatus page(unsigned i,uint64_t &pa){return source.page(first+i,pa);}};
    MMUStatus status=OK;
    auto map=[&](unsigned at,unsigned bytes,unsigned role) {
        if(status!=OK)return;Slice source{pages,at/Page};
        status=role==0?tables.mapCPReadWrite(address+at,bytes/Page,source):
            role==1?tables.mapCPReadOnly(address+at,bytes/Page,source):
            tables.map(address+at,bytes/Page,source,role==2?1:3);
    };
    for(unsigned i=0;i<Count;++i)map(record(i),65536,0);
    map(Roots,Page,0);map(MMU,Page,1);map(Control,Page,3);
    for(unsigned i=1;i<Count;++i)map(ring(i),RingDwords*4,2);
    return status; // fences and all guard pages stay absent from private roots
}
}

// One hardware CP, four independently owned submission/completion channels.
// The GPU gate serializes this object. No user PM4 or user address chooses a
// context bank. Independent non-GMEM IBs can yield inside a job under its
// private root. Shader/GMEM fine-grain checkpoints are not enabled.
template<class Registers> class PriorityEngine {
    Registers &r;
    uint32_t *arena=nullptr;uint64_t arenaVA=0,kernelRoot=0,primaryVA=0,primaryReadVA=0;
    unsigned current=0,target=0;bool configured=false,pending=false,broken=false,progressReady=false,pendingWake=false;
    uint64_t requestedAt=0;uint32_t outgoingWrite=0;
    uint32_t desired[PriorityRings::Count]{},heldRead[PriorityRings::Count]{};
    uint32_t acknowledged[PriorityRings::Count]{},lastProgress[PriorityRings::Count]{};
    uint32_t wakeSequence[PriorityRings::Count]{};
    struct View {
        PriorityEngine &owner;unsigned id;
        uint32_t read(uint32_t reg){return owner.read(id,reg);}
        void write(uint32_t reg,uint32_t value){owner.write(id,reg,value);}
        void publish(){owner.r.publish();}void acquire(){owner.r.acquire();}
        void delay(unsigned us){owner.r.delay(us);}
        uint64_t nanoseconds(){return owner.r.nanoseconds();}
    };
    struct Channel {
        View io;Engine<View> engine;
        Channel(PriorityEngine &owner,unsigned id):io{owner,id},engine(io){}
    } channels[PriorityRings::Count]={{*this,0},{*this,1},{*this,2},{*this,3}};
    uint64_t pair(uint32_t reg){return r.read(reg)|(uint64_t(r.read(reg+4))<<32);}
    PreemptionRecord &record(unsigned id){return *reinterpret_cast<PreemptionRecord *>(arena+PriorityRings::record(id)/4);}
    uint64_t base(unsigned id) const{return id?arenaVA+PriorityRings::ring(id):primaryVA;}
    uint32_t progress(unsigned id) {
        r.acquire();const auto marker=*reinterpret_cast<volatile uint32_t *>(arena+PriorityRings::readPointer(id)/4);
        if(marker!=lastProgress[id]) {
            if(marker>=RingDwords || ((marker-acknowledged[id])&(RingDwords-1))>((desired[id]-acknowledged[id])&(RingDwords-1))) {
                failed(12,{id,marker,acknowledged[id],desired[id],lastProgress[id]});return RingDwords;
            }
            acknowledged[id]=lastProgress[id]=marker;
        }
        // Every marker precedes its protected completion fence. Once ALL
        // posted jobs completed and the owned MMIO ring is empty, its final
        // NULL/yield tail has no earlier live resume point. Keep that CPU floor
        // separate from the unchanged last ME marker across subsequent posts.
        if(!pending && id==current && channels[id].engine.lastIssued()==channels[id].engine.lastCompleted() &&
            r.read(RBRead)==desired[id] && r.read(RBWrite)==desired[id])acknowledged[id]=desired[id];
        return acknowledged[id];
    }
    uint32_t read(unsigned id,uint32_t reg) {
        // MMIO can run ahead of the saved resume PC. Use only ME-retired
        // WHERE_AM_I markers for ring reuse, even on the active channel.
        if(configured && progressReady && reg==RBRead)return progress(id);
        if(configured && reg==RBRead && (pending || id!=current))return pending?heldRead[id]:record(id).read;
        if(configured && reg==RBWrite)return desired[id];
        return r.read(reg);
    }
    void write(unsigned id,uint32_t reg,uint32_t value) {
        if(reg==RBWrite) {
            desired[id]=value;
            if(configured && (pending || id!=current))return;
        }
        r.write(reg,value);
    }
    unsigned owner(const ExecutionToken &token) const {
        for(unsigned i=0;i<PriorityRings::Count;++i)if(token.owner==&channels[i].engine)return i;
        return PriorityRings::Count;
    }
    GPU::Result failed(unsigned code,const uint32_t (&values)[8]={},bool timeout=false) {
        // Capture the rejected comparison before halt/reset destroys its inputs.
        // Code: low byte=check, then outgoing/incoming ring and pending flag.
        if(!failureCode) {
            failureCode=code|(current<<8)|(target<<16)|(uint32_t(pending)<<24);
            for(unsigned i=0;i<8;++i)failureValues[i]=values[i];
        }
        broken=true;if(timeout)++timeouts;return timeout?GPU::Result::Timeout:GPU::Result::Fault;
    }
    bool guardPage(unsigned offset) const {
        // enable() requires an 8-byte aligned CPU arena; every guard starts on
        // a 4KiB boundary. The backing is ordinary CPU-NC RAM, not MMIO. Read
        // both 32-bit guard words in one aligned load without changing coverage
        // or the acquire/barrier and switch-boundary validation points.
        using Pair=uint64_t __attribute__((__may_alias__));
        constexpr uint64_t expected=uint64_t(PriorityRings::Guard)|(uint64_t(PriorityRings::Guard)<<32);
        const auto *pairs=reinterpret_cast<const volatile Pair *>(arena+offset/4);
        for(unsigned i=0;i<PriorityRings::Page/sizeof(Pair);++i)if(pairs[i]!=expected)return false;
        return true;
    }
    bool intact(bool guardPages=true) {
        using namespace PriorityRings;
        for(unsigned i=0;i<Count;++i) {
            const auto &p=record(i);
            if(p.magic!=PreemptionProbe::Magic || p.control!=RingControl || p.base!=base(i) ||
                p.counter!=arenaVA+counter(i) || p.readAddress!=(i?arenaVA+readPointer(i):primaryReadVA) ||
                p.read>=RingDwords || p.write>=RingDwords || arena[(cursor(i)+12)/4]!=Guard ||
                arena[idleGate(i)/4]!=wakeSequence[i] || arena[idleGate(i)/4+1]!=Guard)return false;
            if(guardPages && !guardPage(PriorityRings::record(i)+65536))return false;
        }
        if(guardPages) {
            for(unsigned i=1;i<Count;++i)if(!guardPage(ring(i)+RingDwords*4))return false;
            if(!guardPage(Bytes-Page))return false;
        }
        return true;
    }
    GPU::Result switchesPoll() {
        using namespace PreemptionProbe;
        if(!configured)return GPU::Result::Success;
        r.acquire();const auto irq=r.read(InterruptStatus);
        // CP writes context banks only during a switch. Check all eight guard
        // pages before requesting it and after its real save/restore IRQ. In
        // between, keep checking headers and the per-job root-store guards;
        // private jobs never map the guard pages. Avoid 32KiB of NC reads on
        // every ordinary submission/completion poll.
        const auto cpError=r.read(CPInterruptStatus);
        if((irq&ErrorIRQs) || (cpError&0x3f))return failed(1,{irq,cpError});
        if(!intact(irq&SwitchIRQ))return failed(2);
        if(irq&SwitchIRQ) {
            const auto control=r.read(ContextSwitch),rbControl=r.read(RBControl);const auto rbBase=pair(RBBase),expectedBase=base(target);
            if(!pending || control || rbBase!=expectedBase || rbControl!=RingControl)
                return failed(3,{uint32_t(pending),control,uint32_t(rbBase),uint32_t(rbBase>>32),uint32_t(expectedBase),uint32_t(expectedBase>>32),rbControl,RingControl});
            // Only the real completion IRQ transfers MMIO ownership. New posts
            // during the switch remained software cursors, as in KGSL's WPTR
            // update after preemption. Never write the outgoing hardware ring.
            const auto &incoming=record(target);const auto restoredRead=r.read(RBRead);
            const auto restoredWrite=r.read(RBWrite);const auto readAddress=pair(ReadPointerAddress);
            if(restoredWrite!=incoming.write || readAddress!=incoming.readAddress ||
                restoredRead>=RingDwords || ((restoredRead-incoming.read)&(RingDwords-1))>
                ((incoming.write-incoming.read)&(RingDwords-1)))
                return failed(4,{restoredWrite,incoming.write,restoredRead,incoming.read,uint32_t(readAddress),uint32_t(readAddress>>32),uint32_t(incoming.readAddress),uint32_t(incoming.readAddress>>32)});
            const auto &saved=record(current);
            if(saved.write!=outgoingWrite || ((saved.read-heldRead[current])&(RingDwords-1))>
                ((outgoingWrite-heldRead[current])&(RingDwords-1)))
                return failed(5,{saved.read,heldRead[current],saved.write,outgoingWrite,desired[current],incoming.write,restoredRead,irq});
            if(saved.read==outgoingWrite) {
                // The saved resume PC, unlike MMIO fetch lookahead, proves the
                // outgoing tail was consumed. Acquire its real fence and ME
                // marker before advancing the CPU floor past that last marker.
                uint32_t completed=0;const auto status=channels[current].engine.poll(completed);
                if(status!=GPU::Result::Success){broken=true;return status;}
                if(completed==channels[current].engine.lastIssued()) {
                    acknowledged[current]=outgoingWrite;
                    // A CPU request is not execution proof. Count only a wake
                    // tail consumed through its saved end PC, after a real
                    // switch IRQ and the protected fence/ME marker checks.
                    if(pendingWake)++idleWakeVerified;
                }
            }
            r.write(InterruptClear,SwitchIRQ);current=target;pending=false;pendingWake=false;++switches;
            r.write(RBWrite,desired[current]);
        }
        if(pending) {
            const auto now=r.nanoseconds();if(now<requestedAt || now-requestedAt>=PriorityRings::SwitchTimeoutNS)
                return failed(6,{uint32_t(requestedAt),uint32_t(requestedAt>>32),uint32_t(now),uint32_t(now>>32),
                    record(target).read,record(target).write,r.read(ContextSwitch),r.read(RBBase)},true);
        }
        return GPU::Result::Success;
    }
    GPU::Result schedule() {
        using namespace PreemptionProbe;
        if(!configured || pending)return GPU::Result::Success;
        unsigned next=PriorityRings::Count;
        for(unsigned i=0;i<PriorityRings::Count;++i) {
            const auto readPointer=progressReady?progress(i):(i==current?r.read(RBRead):record(i).read);
            if(readPointer>=RingDwords)return failed(7,{i,readPointer});
            heldRead[i]=readPointer;
            if(next==PriorityRings::Count && readPointer!=desired[i])next=i;
        }
        if(next==PriorityRings::Count || next==current)return GPU::Result::Success;
        if(!intact())return failed(2);
        if(r.read(ContextSwitch) || (r.read(InterruptStatus)&SwitchIRQ))return failed(8);
        const auto *root=arena+PriorityRings::cursor(next)/4;
        const uint64_t ttbr=root[0]|(uint64_t(root[1])<<32);
        const PageTableContext context{ttbr,kernelRoot};
        if((ttbr!=kernelRoot && !context.valid()) || root[2] || root[3]!=PriorityRings::Guard)return failed(9,{next,root[0],root[1],root[2],root[3]});
        bool wake=false;
        // A late request can arrive after the old ring consumed its last yield.
        // Only an actually completed, empty kernel-root ring can be awakened;
        // a running IB continues to its existing checkpoint without extra work.
        if(channels[current].engine.lastIssued()==channels[current].engine.lastCompleted() &&
            r.read(RBRead)==desired[current] && r.read(RBWrite)==desired[current]) {
            const auto *out=arena+PriorityRings::cursor(current)/4;
            if((out[0]|(uint64_t(out[1])<<32))!=kernelRoot || out[2] || wakeSequence[current]==UINT32_MAX)
                return failed(14,{current,out[0],out[1],out[2],wakeSequence[current]});
            const auto result=channels[current].engine.wakeForPreemption(arenaVA+PriorityRings::idleGate(current),wakeSequence[current]+1);
            if(result==GPU::Result::Busy)return GPU::Result::Success;
            if(result!=GPU::Result::Success)return failed(14,{current,uint32_t(result)});
            ++wakeSequence[current];wake=true;
        }
        auto *mmu=arena+PriorityRings::MMU/4;
        mmu[2]=uint32_t(ttbr);mmu[3]=uint32_t(ttbr>>32);mmu[5]=root[2];
        record(next).write=desired[next];r.publish();
        const uint64_t address=arenaVA+PriorityRings::record(next);
        r.write(RestoreAddress,uint32_t(address));r.write(RestoreAddress+4,uint32_t(address>>32));
        target=next;outgoingWrite=desired[current];requestedAt=r.nanoseconds();pending=true;pendingWake=wake;++requests;
        r.write(ContextSwitch,1);
        if(wake) {
            // Publish the request before releasing the CPU-owned gate. The
            // outgoing WPTR was written before the request; do not touch it
            // after hardware may have restored a different ring.
            r.publish();arena[PriorityRings::idleGate(current)/4]=wakeSequence[current];r.publish();++idleWakeRequests;
        }
        return GPU::Result::Success;
    }
public:
    uint64_t requests=0,switches=0,timeouts=0;
    uint64_t idleWakeRequests=0,idleWakeVerified=0;
    uint32_t failureCode=0,failureValues[8]{};
    void captureExternalFault() {
        // Family restart and submission watchdogs can stop us before the CP
        // switch deadline. Preserve that exact hardware state in the existing
        // first-failure record; code13 identifies the external fault path.
        if(!configured || failureCode)return;
        r.acquire();
        failed(13,{r.read(ContextSwitch),r.read(RBBase),r.read(RBBase+4),
            r.read(RBRead),r.read(RBWrite),desired[current],record(target).read,record(target).write});
    }
    explicit PriorityEngine(Registers &registers):r(registers){}
    PriorityEngine(const PriorityEngine &)=delete;PriorityEngine &operator=(const PriorityEngine &)=delete;
    bool ready() const{return !broken && channels[0].engine.ready();}
    bool ownsHardware() const{return channels[0].engine.ownsHardware();}
    bool enabled() const{return configured;}
    void copyTimelines(uint64_t (&out)[PriorityRings::Count][4]) const {
        for(unsigned i=0;i<PriorityRings::Count;++i) {
            out[i][0]=i;out[i][1]=channels[i].engine.epoch();
            out[i][2]=channels[i].engine.lastIssued();out[i][3]=channels[i].engine.lastCompleted();
        }
    }
    bool switching() const{return pending;}
    unsigned activeRing() const{return current;}
    unsigned ringForPriority(uint32_t priority) const{return configured?4-priorityRank(priority):0;}
    bool sameRing(const ExecutionToken &a,const ExecutionToken &b) const{return owner(a)<PriorityRings::Count && owner(a)==owner(b);}
    bool belongsTo(const ExecutionToken &a,unsigned id) const{return id<PriorityRings::Count && owner(a)==id;}
    uint32_t lastIssued(unsigned id=0) const{return id<PriorityRings::Count?channels[id].engine.lastIssued():0;}
    uint32_t lastCompleted(unsigned id=0) const{return id<PriorityRings::Count?channels[id].engine.lastCompleted():0;}
    bool executionSubmitted(const ExecutionToken &t) const{const auto i=owner(t);return ready() && i<PriorityRings::Count && channels[i].engine.executionSubmitted(t);}
    bool executionDone(const ExecutionToken &t) const{const auto i=owner(t);return executionSubmitted(t) && t.sequence<=lastCompleted(i);}
    GPU::Result start(const PlatformContract &p,volatile uint32_t *ring,uint64_t ringVA,volatile uint32_t *fence,uint64_t fenceVA,EngineStartOptions o={}) {
        if(configured)return GPU::Result::Invalid;broken=false;current=target=0;pending=false;progressReady=false;pendingWake=false;primaryVA=ringVA;
        failureCode=0;for(auto &value:failureValues)value=0;
        return channels[0].engine.start(p,ring,ringVA,fence,fenceVA,o);
    }
    GPU::Result enable(uint32_t *cpu,uint64_t address,uint64_t root) {
        using namespace PriorityRings;
        if(!ready() || configured || !cpu || (reinterpret_cast<uintptr_t>(cpu)&7) || (address&4095) || !deviceRange(address,Bytes) || !root ||
            lastIssued()!=lastCompleted() || r.read(RBRead)!=r.read(RBWrite) || pair(PreemptionProbe::SMMUInfo) ||
            r.read(ContextSwitch) || (r.read(InterruptStatus)&PreemptionProbe::SwitchIRQ))return GPU::Result::Invalid;
        arena=cpu;arenaVA=address;kernelRoot=root;primaryReadVA=pair(PreemptionProbe::ReadPointerAddress);
        for(unsigned n=0;n<Bytes/4;++n)arena[n]=Guard;
        for(unsigned i=0;i<Count;++i) {
            for(unsigned n=PriorityRings::record(i)/4;n<(PriorityRings::record(i)+65536)/4;++n)arena[n]=0;
            auto &p=record(i);p={PreemptionProbe::Magic,0,0,RingControl,i?0:r.read(RBRead),i?0:r.read(RBWrite),
                i?address+readPointer(i):primaryReadVA,base(i),address+counter(i)};
            for(unsigned n=0;n<64/4;++n)arena[counter(i)/4+n]=0;
            auto *cursor=arena+PriorityRings::cursor(i)/4;cursor[0]=uint32_t(root);cursor[1]=uint32_t(root>>32);cursor[2]=0;
            arena[readPointer(i)/4]=p.read;arena[readPointer(i)/4+1]=0;
            wakeSequence[i]=0;arena[idleGate(i)/4]=0;
            desired[i]=p.write;heldRead[i]=acknowledged[i]=lastProgress[i]=p.read;
        }
        auto *mmu=arena+MMU/4;mmu[0]=0x3618cda3;mmu[1]=0;mmu[2]=uint32_t(root);mmu[3]=uint32_t(root>>32);mmu[4]=0xdecafbad;mmu[5]=0;
        configured=true;
        for(unsigned i=1;i<Count;++i) {
            const auto attached=channels[i].engine.attachParked(arena+ring(i)/4,address+ring(i),arena+fence(i)/4,address+fence(i));
            if(attached!=GPU::Result::Success)return failed(10,{i,uint32_t(attached)});
            if(channels[i].engine.armPreemption(address+PriorityRings::record(i),address+PriorityRings::cursor(i),false,address+readPointer(i))!=GPU::Result::Success)return failed(10,{i});
        }
        r.publish();r.write(PreemptionProbe::SMMUInfo,uint32_t(address+MMU));r.write(PreemptionProbe::SMMUInfo+4,uint32_t((address+MMU)>>32));
        const auto primed=channels[0].engine.armPreemption(address+PriorityRings::record(0),address+PriorityRings::cursor(0),true,address+readPointer(0));
        if(primed!=GPU::Result::Success){broken=true;return primed;}
        // Priming proved its protected fence and empty MMIO ring. Its marker
        // is ordered before that fence; the final yield remains the last packet.
        r.acquire();lastProgress[0]=arena[readPointer(0)/4];acknowledged[0]=desired[0];
        progressReady=true;
        r.write(InterruptMask,r.read(InterruptMask)|PreemptionProbe::SwitchIRQ);
        return intact()?GPU::Result::Success:failed(2);
    }
    GPU::Result kick(){if(!ready())return GPU::Result::Offline;const auto status=switchesPoll();return status==GPU::Result::Success?schedule():status;}
    GPU::Result poll(uint32_t &done) {
        if(!ready())return GPU::Result::Offline;
        auto result=switchesPoll();if(result!=GPU::Result::Success)return result;
        for(unsigned i=0;i<(configured?PriorityRings::Count:1);++i) {
            uint32_t observed=0;result=channels[i].engine.poll(observed);if(result!=GPU::Result::Success){broken=true;return result;}
            if(!i)done=observed;
        }
        return schedule();
    }
    bool submissionSpace(uint32_t n,bool profile,unsigned id=0){return ready() && id<(configured?PriorityRings::Count:1) && channels[id].engine.submissionSpace(n,profile);}
    GPU::Result postBatch(const IndirectBuffer *b,uint32_t n,uint32_t &s,const PageTableContext *c=nullptr,ExecutionToken *t=nullptr,uint64_t phase=0,
        const ExecutionToken *deps=nullptr,uint32_t depCount=0,unsigned id=0,bool independentIBs=false,bool computeCheckpoint=false) {
        if(!ready())return GPU::Result::Offline;
        if(id>=(configured?PriorityRings::Count:1) || (configured && !t))return GPU::Result::Invalid;
        const auto result=channels[id].engine.postBatch(b,n,s,c,t,phase,deps,depCount,independentIBs,computeCheckpoint);
        // Posting owns the receipt even if scheduling subsequently faults. The
        // driver records this post before poll/stop drains the entire graph.
        return result;
    }
    GPU::Result post(uint64_t a,uint32_t n,uint32_t &s,const PageTableContext *c=nullptr,ExecutionToken *t=nullptr,uint64_t phase=0,
        const ExecutionToken *deps=nullptr,uint32_t depCount=0,unsigned id=0,bool computeCheckpoint=false) {
        const IndirectBuffer ib{a,n,0};return postBatch(&ib,1,s,c,t,phase,deps,depCount,id,false,computeCheckpoint);
    }
    bool executionInterval(const ExecutionToken &t,uint64_t &a,uint64_t &b){const auto i=owner(t);return ready() && i<PriorityRings::Count && channels[i].engine.executionInterval(t,a,b);}
    bool executionCoreInterval(const ExecutionToken &t,uint64_t &a,uint64_t &b){const auto i=owner(t);return ready() && i<PriorityRings::Count && channels[i].engine.executionCoreInterval(t,a,b);}
    bool executionBusyInterval(const ExecutionToken &t,uint64_t &a,uint64_t &b){const auto i=owner(t);return ready() && i<PriorityRings::Count && channels[i].engine.executionBusyInterval(t,a,b);}
    bool retireExecution(const ExecutionToken &t){const auto i=owner(t);return ready() && i<PriorityRings::Count && channels[i].engine.retireExecution(t);}
    GPU::Result probeEvents(EventProbeReport &p){return configured?GPU::Result::Busy:channels[0].engine.probeEvents(p);}
    GPU::Result probePreemption(const PreemptionProbeMemory &m,PreemptionProbeReport &p){return configured?GPU::Result::Busy:channels[0].engine.probePreemption(m,p);}
    template<class F> GPU::Result idlePowerTransition(F f){return configured?GPU::Result::Busy:channels[0].engine.idlePowerTransition(f);}
    bool stop() {
        const bool stopped=channels[0].engine.stop();if(!stopped)return false;
        for(unsigned i=1;i<PriorityRings::Count;++i)if(!channels[i].engine.stop())return false;
        if(configured){r.write(PreemptionProbe::SMMUInfo,0);r.write(PreemptionProbe::SMMUInfo+4,0);}
        configured=pending=progressReady=false;return true;
    }
};
}
