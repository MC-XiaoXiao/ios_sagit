// SPDX-License-Identifier: BSD-2-Clause
#pragma once
#include "AdrenoSubmit.h"

namespace Adreno {
// A540 protocol facts: Linux adc218676eef25575469234709c2d87185ca223a
// a5xx_gpu.h/a5xx_preempt.c (The Linux Foundation, 2017), and KGSL
// d152ec623891d141ad5231ef5033c068e82ba1b1 adreno_a5xx{,_preempt}.c/h.
// PM4/register numbers: Mesa 24.3.4, 769e51468b49b2a42f0a0eaf71cf9eed5ff4e5de.
// Startup-only CP work, with an optional dedicated private root. No client
// resource or native job is admitted by this diagnostic.
struct PreemptionRecord {
    uint32_t magic,info,data,control,read,write;
    uint64_t readAddress,base,counter;
};
static_assert(sizeof(PreemptionRecord)==48 && __builtin_offsetof(PreemptionRecord,readAddress)==24 &&
    __builtin_offsetof(PreemptionRecord,base)==32 && __builtin_offsetof(PreemptionRecord,counter)==40,"A5xx record prefix");
namespace PreemptionProbe {
constexpr uint32_t Magic=0x27c4bafc,RecordBytes=65536,GuardBytes=4096,Guard=0x71a5b39d;
constexpr uint32_t Record0=0,Record1=RecordBytes+GuardBytes,Control=2*(RecordBytes+GuardBytes);
constexpr uint32_t SMMURecord=Control+4096,SecondaryRing=SMMURecord+4096,Bytes=SecondaryRing+RingDwords*4+GuardBytes;
constexpr uint32_t Counter0=Control+64,Counter1=Control+128;
constexpr uint32_t Read0=Control,Read1=Control+4,Marker0=Control+16,Marker1=Control+20,SecondaryFence=Control+24;
// Leave a request window for SMMU record publication and register writes too.
// 1536 four-word stores plus both tails still fit the32KiB primary ring.
constexpr uint32_t Writes=1536,SwitchIRQ=1u<<8;
constexpr uint32_t RestoreAddress=0x83c*4,SaveAddress=0x83e*4,SMMUInfo=0x840*4;
constexpr uint32_t ReadPointerAddress=0x0804*4;
constexpr uint32_t MaxPolls=10000,PollUS=10;
constexpr uint64_t TimeoutNS=100000000;
static_assert(!(Bytes&4095) && Counter1+64<=Control+4096,"bounded NC probe banks");
// Only these kernel-owned banks enter the private root. Match KGSL: context
// saves are privileged RW, incoming MMU state is privileged RO, fetch rings
// are ordinary RO. Counters/markers retain ordinary RW; guards remain absent.
template<class Tables,class Pages> MMUStatus mapPrivate(Tables &tables,uint64_t address,Pages &pages) {
    struct Slice {
        Pages &source;unsigned first;
        MMUStatus page(unsigned index,uint64_t &pa){return source.page(first+index,pa);}
    };
    MMUStatus status=OK;
    auto map=[&](unsigned first,unsigned bytes,bool privileged,bool writable) {
        if(status!=OK)return;
        Slice source{pages,first/4096};const auto va=address+first;const unsigned n=bytes/4096;
        status=privileged ? (writable?tables.mapCPReadWrite(va,n,source):tables.mapCPReadOnly(va,n,source)) :
            tables.map(va,n,source,writable?3:1);
    };
    map(Record0,RecordBytes,true,true);map(Record1,RecordBytes,true,true);
    map(SMMURecord,4096,true,false);
    map(Control,4096,false,true);map(SecondaryRing,RingDwords*4,false,false);
    return status;
}
inline GPU::Result prefix(Encoder &e,uint64_t record,bool enabled) {
    const uint32_t zero=0,one=1,address[]={uint32_t(record),uint32_t(record>>32)};
    // Ring-level only. No fine-grain/IB checkpoint, GMEM or MMU restore claim.
    if(e.packet(0x69,&zero,1)!=GPU::Result::Success || e.packet(0x5f,&zero,1)!=GPU::Result::Success ||
        e.regs(SaveAddress/4,address,2)!=GPU::Result::Success || e.packet(0x5f,&one,1)!=GPU::Result::Success ||
        e.packet(0x6a,&zero,1)!=GPU::Result::Success)return GPU::Result::NoResources;
    const uint32_t mode[5]={};const uint32_t yield=enabled?1:0;
    if(e.packet(0x6c,mode,5)!=GPU::Result::Success || e.packet(0x1c,&yield,1)!=GPU::Result::Success)return GPU::Result::NoResources;
    return GPU::Result::Success;
}
inline GPU::Result yield(Encoder &e) {
    // NULL destination suppresses a data write; request the real CP_SW IRQ.
    const uint32_t values[]={0,0,1,1};return e.packet(0x6b,values,4);
}
}
struct PreemptionProbeMemory {
    uint32_t *cpu=nullptr;uint64_t address=0;uint32_t bytes=0;
    uint64_t kernelRoot=0,secondaryRoot=0;
    void *observer=nullptr;
    bool (*contextSelected)(void *,uint64_t)=nullptr;
};
struct PreemptionProbeReport {
    enum Phase : uint32_t {Preflight,Priming,Primed,Posted,SwitchedOut,SecondaryCompleted,SwitchedBack,Restored};
    uint32_t phase=Preflight,switches=0,primaryPending=0,primaryMarker=0,secondaryMarker=0;
    uint32_t sequence=0,recordRead[2]{},recordWrite[2]{},polls[2]{};
};
template<class Registers> GPU::Result Engine<Registers>::probePreemption(
    const PreemptionProbeMemory &memory,PreemptionProbeReport &report) {
    using namespace PreemptionProbe;
    report={};
    if(!ready())return GPU::Result::Offline;
    if(!memory.cpu || (reinterpret_cast<uintptr_t>(memory.cpu)&7) || memory.bytes!=Bytes ||
        (memory.address&4095) || !deviceRange(memory.address,Bytes))return GPU::Result::Invalid;
    const bool privateRoot=memory.secondaryRoot!=0;
    const PageTableContext roots{memory.secondaryRoot,memory.kernelRoot};
    if(privateRoot ? (!roots.valid() || !memory.observer || !memory.contextSelected ||
        !memory.contextSelected(memory.observer,memory.kernelRoot)) :
        (memory.kernelRoot || memory.observer || memory.contextSelected))return GPU::Result::Invalid;
    const auto primaryBase=read64(RBBase),primaryReadAddress=read64(ReadPointerAddress);
    auto overlap=[](uint64_t a,uint64_t n,uint64_t b,uint64_t m){return a<b+m && b<a+n;};
    if(overlap(memory.address,Bytes,primaryBase,RingDwords*4) || overlap(memory.address,Bytes,fenceVA,4096))return GPU::Result::Invalid;
    if(!refreshRead())return GPU::Result::Fault;
    if(issued!=completed || read!=write || r.read(ContextSwitch) ||
        (r.read(InterruptStatus)&SwitchIRQ) || r.read(RBControl)!=RingControl || read64(SMMUInfo))return GPU::Result::Busy;
    for(const auto &record:executions)if(record.sequence)return GPU::Result::Busy;
    if(issued>UINT32_MAX-3)return GPU::Result::NoResources;
    const auto savedMask=r.read(InterruptMask);
    if(savedMask&SwitchIRQ)return GPU::Result::Busy;
    // Kernel-only NC memory remains retained on every failure. The caller must
    // halt/drain CP and AXI, or quarantine its complete mapping graph.
    auto fail=[&](GPU::Result status){broken=true;return status;};
    auto *cpu=memory.cpu;volatile uint32_t *cells=cpu;
    const auto secondaryBase=memory.address+SecondaryRing;
    for(unsigned i=0;i<Bytes/4;++i)cpu[i]=Guard;
    for(unsigned which=0;which<2;++which) {
        const auto offset=which?Record1:Record0;
        for(unsigned i=0;i<RecordBytes/4;++i)cpu[offset/4+i]=0;
        auto *header=reinterpret_cast<PreemptionRecord *>(cpu+offset/4);
        // rptr_addr is CP-saved hardware context (Linux a5xx_gpu.h), not
        // immutable CPU seed data. Preserve the outgoing ring's actual value,
        // even with NO_UPDATE; only the new ring receives our private shadow.
        *header={Magic,0,0,RingControl,which?0:read,which?0:write,
            which?memory.address+Read1:primaryReadAddress,which?secondaryBase:primaryBase,memory.address+(which?Counter1:Counter0)};
    }
    for(unsigned i=0;i<8;++i)cpu[Control/4+i]=0;
    for(unsigned i=0;i<32;++i)cpu[Counter0/4+i]=0;
    for(unsigned i=0;i<RingDwords;++i)cpu[SecondaryRing/4+i]=0;
    // KGSL a5xx_cp_smmu_info: magic,pad,TTBR0,unused-ASID,CONTEXTIDR.
    // CONTEXTIDR=0 is required by the existing private-root mapper contract.
    uint64_t incomingRoot=memory.kernelRoot;
    if(privateRoot) {
        cpu[SMMURecord/4]=0x3618cda3;cpu[SMMURecord/4+1]=0;
        cpu[SMMURecord/4+2]=uint32_t(incomingRoot);cpu[SMMURecord/4+3]=uint32_t(incomingRoot>>32);
        cpu[SMMURecord/4+4]=0xdecafbad;cpu[SMMURecord/4+5]=0;
    }
    auto intact=[&]() {
        for(unsigned i=RecordBytes/4;i<(RecordBytes+GuardBytes)/4;++i)if(cells[i]!=Guard || cells[Record1/4+i]!=Guard)return false;
        for(unsigned i=8;i<16;++i)if(cells[Control/4+i]!=Guard)return false;
        for(unsigned i=192/4;i<4096/4;++i)if(cells[Control/4+i]!=Guard)return false;
        for(unsigned i=privateRoot?6:0;i<4096/4;++i)if(cells[SMMURecord/4+i]!=Guard)return false;
        if(privateRoot && (cells[SMMURecord/4]!=0x3618cda3 || cells[SMMURecord/4+1] ||
            (cells[SMMURecord/4+2]|(uint64_t(cells[SMMURecord/4+3])<<32))!=incomingRoot ||
            cells[SMMURecord/4+4]!=0xdecafbad || cells[SMMURecord/4+5]))return false;
        for(unsigned i=(SecondaryRing+RingDwords*4)/4;i<Bytes/4;++i)if(cells[i]!=Guard)return false;
        if(cells[Control/4+2] || cells[Control/4+3] || cells[Control/4+7] ||
            cells[Read0/4]>=RingDwords || cells[Read1/4]>=RingDwords ||
            cells[Marker0/4]>Writes+1 || cells[Marker1/4]>2 || cells[SecondaryFence/4]>1)return false;
        for(unsigned which=0;which<2;++which) {
            const unsigned at=(which?Record1:Record0)/4;
            auto pair=[&](unsigned n){return cells[at+n]|(uint64_t(cells[at+n+1])<<32);};
            if(cells[at]!=Magic || cells[at+3]!=RingControl || cells[at+4]>=RingDwords || cells[at+5]>=RingDwords ||
                pair(6)!=(which?memory.address+Read1:primaryReadAddress) || pair(8)!=(which?secondaryBase:primaryBase) ||
                pair(10)!=memory.address+(which?Counter1:Counter0))return false;
        }
        return true;
    };
    auto healthy=[&]() {
        r.acquire();
        return !(r.read(InterruptStatus)&ErrorIRQs) && !(r.read(Status3)&(1u<<24)) &&
            !(r.read(CPInterruptStatus)&0x3f) && !r.read(TrustControl) && intact();
    };
    uint32_t prefixWords[32]{};Encoder prime(prefixWords,32);
    if(prefix(prime,memory.address+Record0,true)!=GPU::Result::Success)return GPU::Result::Invalid;
    if(((read-write-1)&(RingDwords-1))<prime.size()+5+Writes*4+21)return GPU::Result::Busy;
    // CP_SW must be enabled to observe its completion status on A540. The
    // startup caller still owns the CPU interrupt source; poll and clear each
    // real switch here, then restore the original mask before client admission.
    r.write(InterruptMask,savedMask|SwitchIRQ);
    // Prove the outgoing save address is installed before requesting a switch.
    report.phase=PreemptionProbeReport::Priming;
    for(unsigned i=0;i<prime.size();++i)put(prefixWords[i]);
    const auto primedSequence=++issued;timestamp(primedSequence);r.publish();r.write(RBWrite,write);
    auto expired=[&](uint64_t began) {const auto now=r.nanoseconds();return now<began || now-began>=TimeoutNS;};
    bool primed=false;const auto primedBegin=r.nanoseconds();
    for(unsigned attempt=0;attempt<MaxPolls && !expired(primedBegin);++attempt) {
        uint32_t observed=0;const auto status=poll(observed);
        if(status!=GPU::Result::Success || !healthy())return fail(status==GPU::Result::Success?GPU::Result::Fault:status);
        if(observed==primedSequence && read==write && !(r.read(Status)&~1u)) {primed=true;break;}
        r.delay(PollUS);
    }
    if(!primed)return fail(GPU::Result::Timeout);
    if(read64(SaveAddress)!=memory.address+Record0)return fail(GPU::Result::Fault);
    report.phase=PreemptionProbeReport::Primed;
    const auto primedCursor=write;
    Encoder secondary(cpu+SecondaryRing/4,RingDwords);
    if(prefix(secondary,memory.address+Record1,true)!=GPU::Result::Success ||
        secondary.writeMemory32(memory.address+Marker1,1)!=GPU::Result::Success ||
        yield(secondary)!=GPU::Result::Success || secondary.writeMemory32(memory.address+Marker1,2)!=GPU::Result::Success ||
        secondary.packet(0x12,nullptr,0)!=GPU::Result::Success)return fail(GPU::Result::Invalid);
    const uint32_t secondaryDone[]={4u|(1u<<31),uint32_t(memory.address+SecondaryFence),uint32_t((memory.address+SecondaryFence)>>32),1};
    // Match the A5xx submit tail: fence first, terminal YIELD last. Commands
    // after a checkpoint consume it, leaving an empty ring unable to switch.
    if(secondary.packet(0x46,secondaryDone,4)!=GPU::Result::Success ||
        yield(secondary)!=GPU::Result::Success)return fail(GPU::Result::Invalid);
    cpu[Record1/4+5]=secondary.size();
    // CP_MEM_WRITE work gives the CPU a request window without an unbounded
    // loop, false dependency wait, user code or self-modifying instruction.
    for(unsigned i=1;i<=Writes;++i) {
        put(packet7(0x3d,3));put(uint32_t(memory.address+Marker0));put(uint32_t((memory.address+Marker0)>>32));put(i);
    }
    put(packet7(0x12,0));const uint32_t yieldWords[]={0,0,1,1};
    put(packet7(0x6b,4));for(auto value:yieldWords)put(value);
    put(packet7(0x3d,3));put(uint32_t(memory.address+Marker0));put(uint32_t((memory.address+Marker0)>>32));put(Writes+1);
    put(packet7(0x12,0));const auto primarySequence=++issued;timestamp(primarySequence);report.sequence=primarySequence;
    put(packet7(0x6b,4));for(auto value:yieldWords)put(value);
    report.phase=PreemptionProbeReport::Posted;
    const auto smmu=privateRoot?memory.address+SMMURecord:0;
    r.write(SMMUInfo,uint32_t(smmu));r.write(SMMUInfo+4,uint32_t(smmu>>32));
    r.publish();r.write(RBWrite,write);
    auto switchTo=[&](unsigned which) {
        const auto address=memory.address+(which?Record1:Record0);
        if(privateRoot) {
            incomingRoot=which?memory.secondaryRoot:memory.kernelRoot;
            cpu[SMMURecord/4+2]=uint32_t(incomingRoot);cpu[SMMURecord/4+3]=uint32_t(incomingRoot>>32);
        }
        r.write(InterruptClear,SwitchIRQ);
        r.write(RestoreAddress,uint32_t(address));r.write(RestoreAddress+4,uint32_t(address>>32));
        const auto began=r.nanoseconds();r.publish();r.write(ContextSwitch,1);
        for(unsigned attempt=0;attempt<MaxPolls && !expired(began);++attempt) {
            ++report.polls[which?0:1];
            if(!healthy())return GPU::Result::Fault;
            if(r.read(InterruptStatus)&SwitchIRQ) {
                if(r.read(ContextSwitch) || read64(RBBase)!=(which?secondaryBase:primaryBase) || r.read(RBControl)!=RingControl ||
                    r.read(RBRead)>=RingDwords || r.read(RBWrite)>=RingDwords)return GPU::Result::Fault;
                if(privateRoot && !memory.contextSelected(memory.observer,incomingRoot))return GPU::Result::Fault;
                r.write(InterruptClear,SwitchIRQ);++report.switches;return GPU::Result::Success;
            }
            r.delay(PollUS);
        }
        return GPU::Result::Timeout;
    };
    auto status=switchTo(1);if(status!=GPU::Result::Success)return fail(status);
    report.phase=PreemptionProbeReport::SwitchedOut;
    report.primaryMarker=cells[Marker0/4];
    if(*fence!=primedSequence && *fence!=primarySequence)return fail(GPU::Result::Fault);
    if(*fence==primarySequence && cells[Marker0/4]!=Writes+1)return fail(GPU::Result::Fault);
    report.primaryPending=*fence==primedSequence;
    report.recordRead[0]=cells[Record0/4+4];report.recordWrite[0]=cells[Record0/4+5];
    // Seeded headers precede the proved priming timestamp. Require the CP to
    // have saved the actual posted cursor range, not merely changed RB_BASE.
    if(report.recordWrite[0]!=write || ((report.recordRead[0]-primedCursor)&(RingDwords-1))>
        ((write-primedCursor)&(RingDwords-1)))return fail(GPU::Result::Fault);
    bool secondaryCompleted=false;const auto secondaryBegin=r.nanoseconds();
    for(unsigned attempt=0;attempt<MaxPolls && !expired(secondaryBegin);++attempt) {
        if(!healthy() || read64(RBBase)!=secondaryBase)return fail(GPU::Result::Fault);
        if(cells[SecondaryFence/4]==1 && cells[Marker1/4]==2 && r.read(RBRead)==secondary.size() && !(r.read(Status)&~1u)) {
            secondaryCompleted=true;break;
        }
        r.delay(PollUS);
    }
    if(!secondaryCompleted)return fail(GPU::Result::Timeout);
    report.secondaryMarker=cells[Marker1/4];report.phase=PreemptionProbeReport::SecondaryCompleted;
    // Only a completed outgoing switch permits updating its saved WPTR.
    cpu[Record0/4+5]=write;r.publish();
    status=switchTo(0);if(status!=GPU::Result::Success)return fail(status);
    report.recordRead[1]=cells[Record1/4+4];report.recordWrite[1]=cells[Record1/4+5];
    // This ring's real fence, RPTR and empty state were proved before return.
    // Its saved prefix must describe that same retired cursor.
    if(report.recordRead[1]!=secondary.size() || report.recordWrite[1]!=secondary.size())return fail(GPU::Result::Fault);
    report.phase=PreemptionProbeReport::SwitchedBack;
    // Restore the ordinary, non-preempting ring protocol before opening any
    // client admission. The final real timestamp covers the complete tail.
    Encoder restore(prefixWords,32);
    if(prefix(restore,0,false)!=GPU::Result::Success)return fail(GPU::Result::Invalid);
    for(unsigned i=0;i<restore.size();++i)put(prefixWords[i]);
    report.sequence=++issued;timestamp(issued);r.publish();r.write(RBWrite,write);
    const auto restoreBegin=r.nanoseconds();
    for(unsigned attempt=0;attempt<MaxPolls && !expired(restoreBegin);++attempt) {
        uint32_t observed=0;status=poll(observed);
        if(status!=GPU::Result::Success || !healthy())return fail(status==GPU::Result::Success?GPU::Result::Fault:status);
        if(observed==report.sequence && read==write && !(r.read(Status)&~1u)) {
            if(report.switches!=2 || cells[Marker0/4]!=Writes+1 || cells[Marker1/4]!=2 || cells[SecondaryFence/4]!=1 ||
                r.read(ContextSwitch) || read64(SaveAddress) || read64(RBBase)!=primaryBase ||
                read64(ReadPointerAddress)!=primaryReadAddress)return fail(GPU::Result::Fault);
            if(privateRoot && !memory.contextSelected(memory.observer,memory.kernelRoot))return fail(GPU::Result::Fault);
            r.write(SMMUInfo,0);r.write(SMMUInfo+4,0);
            r.write(RestoreAddress,0);r.write(RestoreAddress+4,0);r.write(InterruptMask,savedMask);
            report.phase=PreemptionProbeReport::Restored;return GPU::Result::Success;
        }
        r.delay(PollUS);
    }
    return fail(GPU::Result::Timeout);
}
}
